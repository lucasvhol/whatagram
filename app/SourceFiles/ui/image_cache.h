// SPDX-License-Identifier: GPL-3.0-or-later
//
// ZF7: byte-budgeted image caches. Decoded pictures are held at their drawn
// size only, and the least recently used go first once a budget is passed
// (the idea of ZapFast v0.22.0's "decode at drawn size, sweep by bytes";
// no code copied).
#pragma once

#include <QtCore/QtGlobal>

#include <functional>
#include <list>
#include <map>
#include <utility>
#include <vector>

namespace Ui::Whatagram {

// Circle-cropped avatars, keyed by (id, device pixels).
inline constexpr auto kAvatarCacheBytes = qint64(32) * 1024 * 1024;
// Decoded photo and video previews in the chat.
inline constexpr auto kPreviewCacheBytes = qint64(128) * 1024 * 1024;
// Shared media keeps its own smaller window of tiles (unchanged budget).
inline constexpr auto kSharedMediaPreviewBytes = qint64(32) * 1024 * 1024;
// A file this large is never read whole into memory for a preview.
inline constexpr auto kMaxInMemoryPreviewBytes = qint64(64) * 1024 * 1024;

// Least-recently-used map whose entries cost bytes. Inserting past the
// budget evicts from the old end; an entry larger than the whole budget is
// not kept.
template <typename Key, typename Value>
class ByteLru final {
public:
	explicit ByteLru(qint64 budget) : _budget(budget) {
	}

	[[nodiscard]] Value *find(const Key &key) {
		const auto i = _index.find(key);
		if (i == _index.end()) {
			return nullptr;
		}
		_order.splice(_order.begin(), _order, i->second);
		return &i->second->value;
	}

	[[nodiscard]] bool contains(const Key &key) const {
		return _index.contains(key);
	}

	// Returns the keys evicted to make room (the new key never is, unless
	// it alone is over the budget).
	std::vector<Key> insert(const Key &key, Value value, qint64 cost) {
		erase(key);
		auto evicted = std::vector<Key>();
		if (cost > _budget) {
			evicted.push_back(key);
			return evicted;
		}
		_order.push_front(Entry{ key, std::move(value), cost });
		_index.emplace(key, _order.begin());
		_bytes += cost;
		while (_bytes > _budget && _order.size() > 1) {
			auto &last = _order.back();
			evicted.push_back(last.key);
			_bytes -= last.cost;
			_index.erase(last.key);
			_order.pop_back();
		}
		return evicted;
	}

	bool erase(const Key &key) {
		const auto i = _index.find(key);
		if (i == _index.end()) {
			return false;
		}
		_bytes -= i->second->cost;
		_order.erase(i->second);
		_index.erase(i);
		return true;
	}

	// Removes every entry the predicate selects; returns how many.
	int eraseIf(const std::function<bool(const Key &)> &remove) {
		auto removed = 0;
		for (auto i = _order.begin(); i != _order.end();) {
			if (remove(i->key)) {
				_bytes -= i->cost;
				_index.erase(i->key);
				i = _order.erase(i);
				++removed;
			} else {
				++i;
			}
		}
		return removed;
	}

	void clear() {
		_order.clear();
		_index.clear();
		_bytes = 0;
	}

	[[nodiscard]] qint64 bytes() const {
		return _bytes;
	}
	[[nodiscard]] qint64 budget() const {
		return _budget;
	}
	[[nodiscard]] std::size_t size() const {
		return _order.size();
	}

private:
	struct Entry {
		Key key;
		Value value;
		qint64 cost = 0;
	};
	using Iterator = typename std::list<Entry>::iterator;

	qint64 _budget = 0;
	qint64 _bytes = 0;
	std::list<Entry> _order;
	std::map<Key, Iterator> _index;
};

} // namespace Ui::Whatagram
