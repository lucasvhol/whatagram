// E3 feasibility spike: Rust core (tokio) -> C++/Qt event delivery via cxx.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The core emits events on its own threads; a coalesced wake callback posts
// one queued call to the Qt main thread, which drains the queue. Measures
// emit->drain latency at several rates and checks memory returns to baseline.

#include "tz-ffi/src/lib.rs.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QTimer>

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <cstdio>
#include <vector>

namespace {

QCoreApplication *gApp = nullptr;
rust::Box<tz::Core> *gCore = nullptr;
std::vector<double> gLatencyUs;
uint64_t gReceived = 0;
uint64_t gDrains = 0;

double PrivateMB() {
	PROCESS_MEMORY_COUNTERS_EX pmc{};
	GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc));
	return pmc.PrivateUsage / 1048576.0;
}

void Drain() {
	++gDrains;
	const auto events = (*gCore)->poll_events(4096);
	const auto now = tz::monotonic_ns();
	for (const auto &e : events) {
		gLatencyUs.push_back((now - e.emitted_ns) / 1000.0);
	}
	gReceived += events.size();
}

// Called on a core thread. Must be thread-safe and cheap.
void Wake(void *) {
	QMetaObject::invokeMethod(gApp, &Drain, Qt::QueuedConnection);
}

void Report(const char *label, uint64_t expected) {
	auto v = gLatencyUs;
	std::sort(v.begin(), v.end());
	const auto p = [&](double q) { return v.empty() ? 0. : v[size_t((v.size() - 1) * q)]; };
	std::printf("%-26s recv=%llu/%llu drains=%llu  latency p50=%.1fus p95=%.1fus p99=%.1fus max=%.1fus  private=%.1fMB\n",
		label, (unsigned long long)gReceived, (unsigned long long)expected,
		(unsigned long long)gDrains, p(.5), p(.95), p(.99), v.empty() ? 0. : v.back(), PrivateMB());
	std::fflush(stdout);
	gLatencyUs.clear();
	gReceived = 0;
	gDrains = 0;
}

struct Phase {
	const char *label;
	uint64_t count;
	uint64_t perSecond;
};

void RunPhases(std::vector<Phase> phases, size_t index) {
	if (index == phases.size()) {
		std::printf("core: emitted=%llu wakes=%llu\n",
			(unsigned long long)(*gCore)->events_emitted(),
			(unsigned long long)(*gCore)->wakes_sent());
		QCoreApplication::quit();
		return;
	}
	const auto phase = phases[index];
	(*gCore)->stress(phase.count, phase.perSecond);
	const auto poll = new QTimer(gApp);
	poll->setInterval(20);
	QObject::connect(poll, &QTimer::timeout, [=] {
		if (gReceived >= phase.count) {
			poll->deleteLater();
			Report(phase.label, phase.count);
			QTimer::singleShot(200, gApp, [=] { RunPhases(phases, index + 1); });
		}
	});
	poll->start();
}

} // namespace

int main(int argc, char *argv[]) {
	QCoreApplication app(argc, argv);
	gApp = &app;
	std::printf("baseline private=%.1fMB\n", PrivateMB());

	auto core = tz::core_start(
		reinterpret_cast<size_t>(&Wake),
		0);
	gCore = &core;
	std::printf("core started private=%.1fMB\n", PrivateMB());

	QTimer::singleShot(100, &app, [] {
		RunPhases({
			{ "100 ev/s x 1000", 1000, 100 },
			{ "10k ev/s x 100k", 100'000, 10'000 },
			{ "burst 1M ev/s x 300k", 300'000, 1'000'000 },
			{ "10k ev/s x 100k (again)", 100'000, 10'000 },
		}, 0);
	});
	const auto result = app.exec();
	core->shutdown();
	std::printf("after shutdown private=%.1fMB\n", PrivateMB());
	return result;
}
