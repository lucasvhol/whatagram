// SPDX-License-Identifier: GPL-3.0-or-later
#include "perf/perf_probe.h"

#include <QtCore/QDebug>
#include <QtCore/QElapsedTimer>
#include <QtCore/QObject>
#include <QtCore/QTimer>

#include <algorithm>
#include <memory>

namespace Perf {
namespace {

constexpr int kTickMs = 16;
constexpr int kReportMs = 10'000;

DrainWindow &Drains() {
	static DrainWindow window;
	return window;
}

} // namespace

bool Enabled() {
	static const bool enabled = qEnvironmentVariableIntValue("WHATAGRAM_PERF") == 1;
	return enabled;
}

void StallWindow::addTick(int64_t lateMs) {
	++_ticks;
	if (lateMs > kThresholdMs) {
		_stalls.push_back(lateMs);
	}
}

int64_t StallWindow::maxMs() const {
	return _stalls.empty() ? 0 : *std::max_element(_stalls.begin(), _stalls.end());
}

int64_t StallWindow::p95Ms() const {
	if (_stalls.empty()) {
		return 0;
	}
	auto sorted = _stalls;
	std::sort(sorted.begin(), sorted.end());
	const auto index = size_t((sorted.size() - 1) * 95 / 100);
	return sorted[index];
}

QString StallWindow::summary() const {
	return QString("perf: ui stalls=%1 max=%2ms p95=%3ms ticks=%4")
		.arg(stalls()).arg(maxMs()).arg(p95Ms()).arg(_ticks);
}

void StallWindow::reset() {
	_stalls.clear();
	_ticks = 0;
}

void DrainWindow::addDrain(int events, const std::map<int, int> &byKind) {
	++_drains;
	_events += events;
	_max = std::max(_max, events);
	for (const auto &[kind, count] : byKind) {
		_byKind[kind] += count;
	}
}

QString DrainWindow::summary() const {
	auto kinds = QStringList();
	for (const auto &[kind, count] : _byKind) {
		kinds.push_back(QString("%1:%2").arg(kind).arg(count));
	}
	return QString("perf: drains=%1 events=%2 max/drain=%3 avg/drain=%4 kinds={%5}")
		.arg(_drains).arg(_events).arg(_max)
		.arg(_drains ? double(_events) / _drains : 0.0, 0, 'f', 1)
		.arg(kinds.join(u' '));
}

void DrainWindow::reset() {
	*this = DrainWindow();
}

void Start(QObject *parent) {
	if (!Enabled() || !parent) {
		return;
	}
	struct State {
		QElapsedTimer clock;
		int64_t expected = 0;
		StallWindow stalls;
	};
	const auto state = std::make_shared<State>();
	state->clock.start();
	state->expected = kTickMs;
	const auto tick = new QTimer(parent);
	tick->setTimerType(Qt::PreciseTimer);
	QObject::connect(tick, &QTimer::timeout, parent, [=] {
		const auto now = state->clock.elapsed();
		state->stalls.addTick(std::max<int64_t>(0, now - state->expected));
		state->expected = now + kTickMs;
	});
	tick->start(kTickMs);
	const auto report = new QTimer(parent);
	QObject::connect(report, &QTimer::timeout, parent, [=] {
		qInfo().noquote() << state->stalls.summary();
		qInfo().noquote() << Drains().summary();
		state->stalls.reset();
		Drains().reset();
	});
	report->start(kReportMs);
}

void NoteDrain(int events, const std::map<int, int> &byKind) {
	Drains().addDrain(events, byKind);
}

} // namespace Perf
