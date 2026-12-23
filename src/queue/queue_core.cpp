/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "queue_core.h"
#include "song_match.h"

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

void QueueCore::drop_queued(const std::string& uri) {
    if (uri.empty()) return;
    const auto before = queue_.size();
    for (const auto& e : queue_) {
        if (e.item.uri == uri) unskip_entry(e.id);
    }
    queue_.erase(std::remove_if(queue_.begin(), queue_.end(), [&](const QueueEntry& e) { return e.item.uri == uri; }),
                 queue_.end());
    if (queue_.size() != before) ++generation_;
}

void QueueCore::skip_in_context(const std::string& uri, const std::string& queue_id) {
    if (uri.empty() || !loaded_) return;
    for (const auto& s : skip_once_) {
        if (s.queue_id == queue_id) return; // already has its place
    }
    for (int p = pos_ + 1; p < static_cast<int>(order_.size()); ++p) {
        const int idx = order_[p];
        if (skipped(idx)) continue;
        if (idx >= 0 && idx < static_cast<int>(tracks_.size()) && tracks_[idx].uri == uri) {
            skip_once_.push_back({idx, queue_id});
            return;
        }
    }
}

void QueueCore::unskip_entry(const std::string& queue_id) {
    skip_once_.erase(std::remove_if(skip_once_.begin(), skip_once_.end(),
                                    [&](const Skip& s) { return s.queue_id == queue_id; }),
                     skip_once_.end());
}

void QueueCore::unskip_track(int track_index) {
    skip_once_.erase(std::remove_if(skip_once_.begin(), skip_once_.end(),
                                    [&](const Skip& s) { return s.track_index == track_index; }),
                     skip_once_.end());
}

void QueueCore::reapply_skips() {
    skip_once_.clear();
    if (has_current_ && current_.queued) skip_in_context(current_.item.uri, current_.id);
    for (const auto& e : queue_) skip_in_context(e.item.uri, e.id);
}

bool QueueCore::skipped(int track_index) const {
    return std::any_of(skip_once_.begin(), skip_once_.end(),
                       [&](const Skip& s) { return s.track_index == track_index; });
}

int QueueCore::next_pos(int from) const {
    const int n = static_cast<int>(order_.size());
    for (int p = from + 1; p < n; ++p) {
        if (!skipped(order_[p])) return p;
    }
    return -1;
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
    autoplay_.clear();
    cleared_ = false;
    ++run_;
    tracks_.clear();
    order_.clear();
    removed_.clear();
    skip_once_.clear();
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
        drop_queued(start->uri);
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
        reapply_skips(); // placeholders may have had no URI yet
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
            if (spotify::same_song(tracks_[i], current_.item)) anchor = i; // relinked: same recording, never the name alone
        }
        if (anchor >= 0) {
            current_.id = "c" + std::to_string(anchor);
            // The list's entry has the song's details (artist, length, links).
            if (!tracks_[anchor].placeholder) current_.item = tracks_[anchor];
        }
    }
    pending_start_ = false;
    rebuild_order(anchor);
    ++generation_;
    if (!has_current_) {
        if (order_.empty()) return false;
        pos_ = 0;
        current_ = context_entry(order_[0]);
        has_current_ = true;
        drop_queued(current_.item.uri);
        reapply_skips();
        return true;
    }
    reapply_skips(); // songs queued before the list loaded take their turn in it
    return false;
}

void QueueCore::play_single(const ListItem& item) {
    push_history();
    context_uri_.clear();
    context_name_.clear();
    autoplay_.clear();
    cleared_ = false;
    ++run_;
    tracks_.clear();
    order_.clear();
    removed_.clear();
    skip_once_.clear();
    pos_ = -1;
    loaded_ = false;
    pending_start_ = false;
    current_ = QueueEntry{};
    current_.id = "s";
    current_.item = item;
    has_current_ = true;
    drop_queued(item.uri);
    ++generation_;
}

void QueueCore::clear() {
    context_uri_.clear();
    context_name_.clear();
    tracks_.clear();
    order_.clear();
    removed_.clear();
    skip_once_.clear();
    pos_ = -1;
    loaded_ = false;
    pending_start_ = false;
    queue_.clear();
    autoplay_.clear();
    cleared_ = false;
    ++run_;
    history_.clear();
    has_current_ = false;
    current_ = QueueEntry{};
    ++generation_;
}

std::optional<QueueEntry> QueueCore::peek_next(bool natural_end) const {
    if (natural_end && repeat_ == Repeat::Track && has_current_) return current_;
    if (!queue_.empty()) return queue_.front();
    if (loaded_ && !order_.empty()) {
        const int p = next_pos(pos_);
        if (p >= 0) return context_entry(order_[p]);
        if (repeat_ == Repeat::Context) return context_entry(order_[0]);
    }
    if (repeat_ != Repeat::Context && list_done() && !autoplay_.empty()) return autoplay_.front();
    return std::nullopt;
}

bool QueueCore::list_done() const {
    if (!context_uri_.empty() && !loaded_) return false; // still loading: unknown
    return !loaded_ || next_pos(pos_) < 0;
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
        drop_queued(current_.item.uri); // other queued copies
        skip_in_context(current_.item.uri, current_.id);
        return true;
    }
    if (loaded_ && !order_.empty()) {
        int p = next_pos(pos_);
        if (p < 0) {
            skip_once_.clear(); // a skip lasts one pass through the list
            if (repeat_ != Repeat::Context) {
                pos_ = static_cast<int>(order_.size()) - 1;
                return take_autoplay();
            }
            p = 0;
        } else {
            // The songs stepped over have had their (one) skip.
            for (int q = pos_ + 1; q < p; ++q) {
                unskip_track(order_[q]);
            }
        }
        pos_ = p;
        current_ = context_entry(order_[p]);
        has_current_ = true;
        return true;
    }
    return take_autoplay();
}

bool QueueCore::take_autoplay() {
    has_current_ = false;
    if (autoplay_.empty() || repeat_ == Repeat::Context || !list_done()) return false;
    current_ = autoplay_.front();
    autoplay_.pop_front();
    has_current_ = true;
    return true;
}

QueueEntry QueueCore::autoplay_entry(const ListItem& item) {
    QueueEntry entry;
    entry.id = "a" + std::to_string(next_autoplay_id_++);
    entry.item = item;
    entry.autoplay = true;
    return entry;
}

void QueueCore::set_autoplay(const std::vector<ListItem>& items) {
    autoplay_.clear();
    for (const auto& item : items) autoplay_.push_back(autoplay_entry(item));
    ++generation_;
}

void QueueCore::drop_autoplay(bool keep_first) {
    const size_t keep = keep_first && !autoplay_.empty() ? 1 : 0;
    if (autoplay_.size() <= keep) return;
    autoplay_.resize(keep);
    ++generation_;
}

void QueueCore::drop_autoplay_song(const std::string& uri) {
    autoplay_.erase(std::remove_if(autoplay_.begin(), autoplay_.end(),
                                   [&](const QueueEntry& e) { return e.item.uri == uri; }),
                    autoplay_.end());
}

void QueueCore::restore_autoplay(const ListItem& current, const std::vector<ListItem>& next) {
    play_single(current);
    current_ = autoplay_entry(current);
    set_autoplay(next);
}

bool QueueCore::needs_autoplay() const {
    if (!has_current_ || cleared_ || repeat_ != Repeat::Off || !queue_.empty() || !autoplay_.empty()) return false;
    if (spotify::kind_from_uri(current_.item.uri) != spotify::ItemKind::Track) return false;
    if (!context_uri_.empty() && !loaded_) return false;
    if (!loaded_) return true; // a single song
    const int next = next_pos(pos_);
    return next < 0 || next_pos(next) < 0;
}

std::vector<std::string> QueueCore::autoplay_seed(size_t max) const {
    std::vector<std::string> uris;
    const auto add = [&](const std::string& uri) {
        if (uri.rfind("spotify:track:", 0) != 0) return;
        uris.erase(std::remove(uris.begin(), uris.end(), uri), uris.end());
        uris.push_back(uri);
    };
    // The list up to here first: a list started near its end has played
    // little, but its songs still say what you're listening to.
    if (loaded_) {
        for (int p = 0; p <= pos_ && p < static_cast<int>(order_.size()); ++p) add(tracks_[order_[p]].uri);
    }
    for (const auto& e : history_) add(e.item.uri);
    if (has_current_) add(current_.item.uri);
    if (uris.size() > max) uris.erase(uris.begin(), uris.end() - static_cast<std::ptrdiff_t>(max));
    return uris;
}

bool QueueCore::back() {
    if (history_.empty()) return false;
    QueueEntry previous = history_.back();
    history_.pop_back();
    if (has_current_ && current_.queued) queue_.push_front(current_);
    if (has_current_ && current_.autoplay) autoplay_.push_front(current_);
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
    const auto picked = std::find_if(autoplay_.begin(), autoplay_.end(), [&](const QueueEntry& e) { return e.id == id; });
    if (picked != autoplay_.end()) {
        // Into autoplay: what is left of the list and the autoplay songs
        // before this one are skipped; queued songs still play next.
        const QueueEntry entry = *picked;
        autoplay_.erase(autoplay_.begin(), picked + 1);
        push_history();
        if (loaded_) pos_ = static_cast<int>(order_.size()) - 1;
        skip_once_.clear();
        current_ = entry;
        has_current_ = true;
        ++generation_;
        return true;
    }
    const auto queued = std::find_if(queue_.begin(), queue_.end(), [&](const QueueEntry& e) { return e.id == id; });
    if (queued != queue_.end()) {
        QueueEntry entry = *queued;
        queue_.erase(queued);
        push_history();
        current_ = entry;
        has_current_ = true;
        drop_queued(entry.item.uri);
        skip_in_context(entry.item.uri, entry.id);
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
    unskip_track(idx);
    drop_queued(current_.item.uri);
    ++generation_;
    return true;
}

void QueueCore::enqueue(const ListItem& item, bool front) {
    QueueEntry entry;
    entry.id = "q" + std::to_string(next_queue_id_++);
    entry.item = item;
    entry.queued = true;
    skip_in_context(entry.item.uri, entry.id);
    drop_autoplay_song(entry.item.uri); // a song plays once
    if (front) {
        queue_.push_front(std::move(entry));
    } else {
        queue_.push_back(std::move(entry));
    }
    ++generation_;
}

void QueueCore::clear_upcoming() {
    queue_.clear();
    autoplay_.clear();
    cleared_ = true;
    skip_once_.clear();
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
    const auto picked = std::find_if(autoplay_.begin(), autoplay_.end(), [&](const QueueEntry& e) { return e.id == id; });
    if (picked != autoplay_.end()) {
        autoplay_.erase(picked);
        ++generation_;
        return true;
    }
    const auto queued = std::find_if(queue_.begin(), queue_.end(), [&](const QueueEntry& e) { return e.id == id; });
    if (queued != queue_.end()) {
        queue_.erase(queued);
        unskip_entry(id); // the list's copy plays again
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
    if (has_current_ && current_.autoplay) {
        // The list is finished; its new order is for the next time.
        rebuild_order(-1);
        pos_ = static_cast<int>(order_.size()) - 1;
        return;
    }
    int anchor = -1;
    if (has_current_) {
        anchor = context_index(current_.id);
    }
    if (anchor < 0 && pos_ >= 0 && pos_ < static_cast<int>(order_.size())) anchor = order_[pos_];
    rebuild_order(anchor);
    reapply_skips();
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
            if (skipped(order_[p])) continue; // already played from the queue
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
    if (repeat_ != Repeat::Context) {
        for (const auto& e : autoplay_) {
            ++count;
            if (out.size() < limit) out.push_back(e);
        }
    }
    if (total) *total = count;
    return out;
}

} // namespace zerospot
