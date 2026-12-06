/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "queue_core.h"

#include <algorithm>

namespace zerospot {

namespace {
constexpr size_t kHistoryLimit = 50;

int context_index(const std::string& id) {
    if (id.size() < 2 || id[0] != 'c') return -1;
    int value = 0;
    for (size_t i = 1; i < id.size(); ++i) {
        if (id[i] < '0' || id[i] > '9') return -1;
        value = value * 10 + (id[i] - '0');
        if (value > 1000000) return -1;
    }
    return value;
}
} // namespace

Repeat repeat_from_string(const std::string& text) {
    if (text == "context") return Repeat::Context;
    if (text == "track") return Repeat::Track;
    return Repeat::Off;
}

const char* repeat_to_string(Repeat repeat) {
    switch (repeat) {
        case Repeat::Context: return "context";
        case Repeat::Track: return "track";
        default: return "off";
    }
}

QueueCore::QueueCore(uint32_t seed) : rng_(seed) {}

QueueEntry QueueCore::context_entry(int track_index) const {
    QueueEntry entry;
    entry.id = "c" + std::to_string(track_index);
    if (track_index >= 0 && track_index < static_cast<int>(tracks_.size())) entry.item = tracks_[track_index];
    return entry;
}

void QueueCore::push_history() {
    if (!has_current_) return;
    history_.push_back(current_);
    while (history_.size() > kHistoryLimit) history_.pop_front();
}

void QueueCore::rebuild_order(int anchor) {
    order_.clear();
    const int n = static_cast<int>(tracks_.size());
    removed_.resize(tracks_.size(), false);
    if (!shuffle_) {
        pos_ = -1;
        for (int i = 0; i < n; ++i) {
            if (i == anchor) pos_ = static_cast<int>(order_.size());
            if (!removed_[i] || i == anchor) order_.push_back(i);
        }
        return;
    }
    for (int i = 0; i < n; ++i) {
        if (i != anchor && !removed_[i]) order_.push_back(i);
    }
    std::shuffle(order_.begin(), order_.end(), rng_);
    if (anchor >= 0 && anchor < n) {
        order_.insert(order_.begin(), anchor);
        pos_ = 0;
    } else {
        pos_ = -1;
    }
}

void QueueCore::begin_context(const std::string& uri, const std::string& name, const std::optional<ListItem>& start,
                              int start_hint, bool shuffle) {
    push_history();
    context_uri_ = uri;
    context_name_ = name;
    tracks_.clear();
    order_.clear();
    removed_.clear();
    pos_ = -1;
    loaded_ = false;
    shuffle_ = shuffle;
    start_hint_ = start_hint;
    if (start) {
        current_ = QueueEntry{};
        current_.id = "s";
        current_.item = *start;
        has_current_ = true;
        pending_start_ = true;
    } else {
        has_current_ = false;
        pending_start_ = false;
    }
    ++generation_;
}

bool QueueCore::load_context(const std::vector<ListItem>& tracks) {
    if (context_uri_.empty()) return false;
    if (loaded_ && tracks.size() == tracks_.size()) {
        // A refresh with more metadata: same songs, same order.
        tracks_ = tracks;
        const int idx = context_index(current_.id);
        if (has_current_ && idx >= 0 && idx < static_cast<int>(tracks_.size()) &&
            tracks_[idx].uri == current_.item.uri && !tracks_[idx].placeholder) {
            current_.item = tracks_[idx];
        }
        ++generation_;
        return false;
    }
    tracks_ = tracks;
    loaded_ = true;
    const int n = static_cast<int>(tracks_.size());
    int anchor = -1;
    if (pending_start_ && has_current_) {
        if (start_hint_ >= 0 && start_hint_ < n && tracks_[start_hint_].uri == current_.item.uri) {
            anchor = start_hint_;
        }
        for (int i = 0; i < n && anchor < 0; ++i) {
            if (tracks_[i].uri == current_.item.uri) anchor = i;
        }
        for (int i = 0; i < n && anchor < 0; ++i) {
            if (!current_.item.title.empty() && tracks_[i].title == current_.item.title) anchor = i;
        }
        if (anchor >= 0) current_.id = "c" + std::to_string(anchor);
    }
    pending_start_ = false;
    rebuild_order(anchor);
    ++generation_;
    if (!has_current_) {
        if (order_.empty()) return false;
        pos_ = 0;
        current_ = context_entry(order_[0]);
        has_current_ = true;
        return true;
    }
    return false;
}

void QueueCore::play_single(const ListItem& item) {
    push_history();
    context_uri_.clear();
    context_name_.clear();
    tracks_.clear();
    order_.clear();
    removed_.clear();
    pos_ = -1;
    loaded_ = false;
    pending_start_ = false;
    current_ = QueueEntry{};
    current_.id = "s";
    current_.item = item;
    has_current_ = true;
    ++generation_;
}

void QueueCore::clear() {
    context_uri_.clear();
    context_name_.clear();
    tracks_.clear();
    order_.clear();
    removed_.clear();
    pos_ = -1;
    loaded_ = false;
    pending_start_ = false;
    queue_.clear();
    history_.clear();
    has_current_ = false;
    current_ = QueueEntry{};
    ++generation_;
}

std::optional<QueueEntry> QueueCore::peek_next(bool natural_end) const {
    if (natural_end && repeat_ == Repeat::Track && has_current_) return current_;
    if (!queue_.empty()) return queue_.front();
    if (loaded_ && !order_.empty()) {
        const int p = pos_ + 1;
        if (p < static_cast<int>(order_.size())) return context_entry(order_[p]);
        if (repeat_ == Repeat::Context) return context_entry(order_[0]);
    }
    return std::nullopt;
}

bool QueueCore::advance(bool natural_end) {
    if (natural_end && repeat_ == Repeat::Track && has_current_) {
        ++generation_;
        return true;
    }
    push_history();
    ++generation_;
    if (!queue_.empty()) {
        current_ = queue_.front();
        queue_.pop_front();
        has_current_ = true;
        return true;
    }
    if (loaded_ && !order_.empty()) {
        int p = pos_ + 1;
        if (p >= static_cast<int>(order_.size())) {
            if (repeat_ != Repeat::Context) {
                pos_ = static_cast<int>(order_.size()) - 1;
                has_current_ = false;
                return false;
            }
            p = 0;
        }
        pos_ = p;
        current_ = context_entry(order_[p]);
        has_current_ = true;
        return true;
    }
    has_current_ = false;
    return false;
}

bool QueueCore::back() {
    if (history_.empty()) return false;
    QueueEntry previous = history_.back();
    history_.pop_back();
    if (has_current_ && current_.queued) queue_.push_front(current_);
    // Going back from a list song: it comes next again.
    const int current_idx = has_current_ ? context_index(current_.id) : -1;
    if (current_idx >= 0 && pos_ >= 0 && pos_ < static_cast<int>(order_.size()) && order_[pos_] == current_idx) --pos_;
    current_ = previous;
    has_current_ = true;
    const int idx = context_index(previous.id);
    if (idx >= 0) {
        const auto it = std::find(order_.begin(), order_.end(), idx);
        if (it != order_.end()) pos_ = static_cast<int>(it - order_.begin());
    }
    ++generation_;
    return true;
}

bool QueueCore::jump(const std::string& id) {
    const auto queued = std::find_if(queue_.begin(), queue_.end(), [&](const QueueEntry& e) { return e.id == id; });
    if (queued != queue_.end()) {
        QueueEntry entry = *queued;
        queue_.erase(queued);
        push_history();
        current_ = entry;
        has_current_ = true;
        ++generation_;
        return true;
    }
    const int idx = context_index(id);
    if (idx < 0 || !loaded_) return false;
    int found = -1;
    for (int p = pos_ + 1; p < static_cast<int>(order_.size()) && found < 0; ++p) {
        if (order_[p] == idx) found = p;
    }
    for (int p = 0; p < static_cast<int>(order_.size()) && found < 0; ++p) {
        if (order_[p] == idx) found = p;
    }
    if (found < 0) return false;
    push_history();
    pos_ = found;
    current_ = context_entry(idx);
    has_current_ = true;
    ++generation_;
    return true;
}

void QueueCore::enqueue(const ListItem& item, bool front) {
    QueueEntry entry;
    entry.id = "q" + std::to_string(next_queue_id_++);
    entry.item = item;
    entry.queued = true;
    if (front) {
        queue_.push_front(std::move(entry));
    } else {
        queue_.push_back(std::move(entry));
    }
    ++generation_;
}

void QueueCore::clear_upcoming() {
    queue_.clear();
    if (loaded_) {
        const int idx = has_current_ ? context_index(current_.id) : -1;
        order_.clear();
        if (idx >= 0) order_.push_back(idx);
        pos_ = order_.empty() ? -1 : 0;
        removed_.assign(tracks_.size(), true);
        if (idx >= 0) removed_[idx] = false;
    }
    if (repeat_ == Repeat::Context) repeat_ = Repeat::Off;
    ++generation_;
}

bool QueueCore::remove(const std::string& id) {
    const auto queued = std::find_if(queue_.begin(), queue_.end(), [&](const QueueEntry& e) { return e.id == id; });
    if (queued != queue_.end()) {
        queue_.erase(queued);
        ++generation_;
        return true;
    }
    const int idx = context_index(id);
    if (idx < 0) return false;
    for (int p = pos_ + 1; p < static_cast<int>(order_.size()); ++p) {
        if (order_[p] == idx) {
            order_.erase(order_.begin() + p);
            if (idx < static_cast<int>(removed_.size())) removed_[idx] = true;
            ++generation_;
            return true;
        }
    }
    // With repeat on, the next round's songs (before the current one).
    for (int p = 0; p <= pos_ && p < static_cast<int>(order_.size()); ++p) {
        if (order_[p] == idx && !(has_current_ && current_.id == id)) {
            order_.erase(order_.begin() + p);
            if (idx < static_cast<int>(removed_.size())) removed_[idx] = true;
            --pos_;
            ++generation_;
            return true;
        }
    }
    return false;
}

void QueueCore::set_shuffle(bool shuffle) {
    shuffle_ = shuffle;
    ++generation_;
    if (!loaded_) return;
    int anchor = -1;
    if (has_current_) {
        anchor = context_index(current_.id);
    }
    if (anchor < 0 && pos_ >= 0 && pos_ < static_cast<int>(order_.size())) anchor = order_[pos_];
    rebuild_order(anchor);
}

std::vector<QueueEntry> QueueCore::upcoming(size_t limit, int* total) const {
    std::vector<QueueEntry> out;
    int count = 0;
    for (const auto& e : queue_) {
        ++count;
        if (out.size() < limit) out.push_back(e);
    }
    if (loaded_) {
        const int n = static_cast<int>(order_.size());
        for (int p = pos_ + 1; p < n; ++p) {
            ++count;
            if (out.size() < limit) out.push_back(context_entry(order_[p]));
        }
        if (repeat_ == Repeat::Context) {
            for (int p = 0; p <= pos_ && p < n; ++p) {
                ++count;
                if (out.size() < limit) out.push_back(context_entry(order_[p]));
            }
        }
    }
    if (total) *total = count;
    return out;
}

} // namespace zerospot
