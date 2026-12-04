#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace classic_chat {

enum class ConsoleScene { Other, World, WorldSelection };

constexpr bool crossesWorldSelection(ConsoleScene from, ConsoleScene to)
{
    return from != ConsoleScene::Other && to != ConsoleScene::Other && from != to;
}

struct SourceRow {
    const std::string* address;
    std::string text;
};

class SourceReplayGuard {
public:
    using Clock = std::chrono::steady_clock;

    bool accept(std::string_view text, Clock::time_point now)
    {
        using namespace std::chrono_literals;
        if (now >= nextPrune_) {
            std::erase_if(seen_, [&](const auto& row) { return now - row.second >= 3s; });
            nextPrune_ = now + 3s;
        }
        auto it = seen_.find(std::string(text));
        if (it == seen_.end()) {
            if (seen_.size() >= 2048) {
                auto oldest = std::min_element(seen_.begin(), seen_.end(),
                    [](const auto& left, const auto& right) { return left.second < right.second; });
                seen_.erase(oldest);
            }
            seen_.emplace(text, now);
            return true;
        }
        const bool fresh = now - it->second >= 3s;
        // Measure the gap from the last source copy, even if it was suppressed.
        it->second = now;
        return fresh;
    }

private:
    std::unordered_map<std::string, Clock::time_point> seen_;
    Clock::time_point nextPrune_{};
};

// The stock deque can keep its blocks, rotate them, or rewrap a run of rows.
// Prefer the old tail's position and content, and keep distinct repeated lines.
template<class RowAt>
size_t newRowsBegin(size_t count, std::span<const SourceRow> tail, RowAt rowAt)
{
    if (tail.empty()) return 0;
    const auto matches = [&](size_t end, size_t length) {
        for (size_t offset = 0; offset < length; ++offset) {
            if (*rowAt(end - offset - 1) != tail[tail.size() - offset - 1].text) return false;
        }
        return true;
    };
    const auto& last = tail.back();
    for (size_t end = count; end > 0; --end) {
        if (rowAt(end - 1) == last.address && *rowAt(end - 1) == last.text &&
            (end == 1 || tail.size() == 1 || matches(end, 2))) {
            return end;
        }
    }

    // A reload can temporarily expose an older prefix. Preserve the cursor
    // when the whole new snapshot ends on a row already observed.
    if (count) {
        const auto* lastVisible = rowAt(count - 1);
        for (const auto& old : tail) {
            if (lastVisible == old.address && *lastVisible == old.text) return count;
        }
    }

    // The old tail can survive a rewrap at a different address. An ordered
    // run distinguishes it from one coincidentally repeated message.
    if (tail.size() >= 2) {
        size_t best = 1, first = 0;
        for (size_t end = 2; end <= count; ++end) {
            if (*rowAt(end - 1) != last.text) continue;
            const size_t length = std::min(end, tail.size());
            if (length > best && matches(end, length)) {
                best = length;
                first = end;
                if (best == tail.size()) break;
            }
        }
        if (first) return first;
    }
    // If row storage moved, recognize the tail of a shortened copy by at
    // least two adjacent rows. Do not rewind the saved suffix to this copy.
    for (size_t oldEnd = tail.size(); oldEnd > 1; --oldEnd) {
        const size_t length = std::min(count, oldEnd);
        if (length < 2) break;
        size_t match = 0;
        while (match < length && *rowAt(count - match - 1) == tail[oldEnd - match - 1].text) ++match;
        if (match == length) return count;
    }
    for (size_t overlap = std::min(count, tail.size()); overlap > 0; --overlap) {
        if (matches(overlap, overlap)) return overlap;
    }
    return 0;
}

// Resume at a copied tail when the raw rows differ only in their decoration.
template<class RowAt, class Key>
size_t reformattedTailEnd(size_t count, std::span<const SourceRow> tail, RowAt rowAt, Key key)
{
    if (count < 2 || tail.size() < 2) return 0;
    std::vector<std::string> old;
    old.reserve(tail.size());
    for (const auto& row : tail) old.push_back(key(row.text));
    if (old.back().empty()) return 0;

    size_t result = 0;
    size_t best = 1;
    const size_t begin = count > 512 ? count - 512 : 0;
    for (size_t end = begin + 2; end <= count; ++end) {
        if (key(*rowAt(end - 1)) != old.back()) continue;
        size_t length = 1;
        bool distinct = false;
        while (length < std::min(end, old.size()) &&
               key(*rowAt(end - length - 1)) == old[old.size() - length - 1]) {
            const auto& prior = old[old.size() - length - 1];
            distinct |= !prior.empty() && prior != old.back();
            ++length;
        }
        if (distinct && length > best) {
            best = length;
            result = end;
        }
    }
    return result;
}

}  // namespace classic_chat
