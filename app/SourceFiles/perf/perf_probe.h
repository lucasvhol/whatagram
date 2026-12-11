// SPDX-License-Identifier: GPL-3.0-or-later
//
// ZF1 performance probe. Off unless WHATAGRAM_PERF=1; when off nothing is
// created and Core::drain pays one cached bool check.
//
// - Stalls: a 16 ms precise timer notes how late each tick fired; a tick
//   more than 50 ms late is a stall. Count, max and p95 (of stalls) are
//   logged once per 10 s window.
// - Drains: events per Core::drain and counts by event kind, logged per
//   10 s window.
// Logs carry only counts and durations.
#pragma once

#include <QtCore/QString>

#include <cstdint>
#include <map>
#include <vector>

class QObject;

namespace Perf {

[[nodiscard]] bool Enabled();

// Lateness samples of one window. Pure, so it is testable.
class StallWindow final {
public:
	static constexpr int64_t kThresholdMs = 50;

	void addTick(int64_t lateMs);
	[[nodiscard]] int stalls() const { return int(_stalls.size()); }
	[[nodiscard]] int64_t ticks() const { return _ticks; }
	[[nodiscard]] int64_t maxMs() const;
	[[nodiscard]] int64_t p95Ms() const;
	[[nodiscard]] QString summary() const;
	void reset();

private:
	std::vector<int64_t> _stalls;
	int64_t _ticks = 0;
};

class DrainWindow final {
public:
	void addDrain(int events, const std::map<int, int> &byKind);
	[[nodiscard]] int drains() const { return _drains; }
	[[nodiscard]] int64_t events() const { return _events; }
	[[nodiscard]] int maxPerDrain() const { return _max; }
	[[nodiscard]] QString summary() const;
	void reset();

private:
	int _drains = 0;
	int64_t _events = 0;
	int _max = 0;
	std::map<int, int64_t> _byKind;
};

// Starts the stall timer and the 10 s reporter, owned by `parent`. No-op
// when disabled.
void Start(QObject *parent);

// Records one Core::drain. Call only when Enabled().
void NoteDrain(int events, const std::map<int, int> &byKind);

} // namespace Perf
