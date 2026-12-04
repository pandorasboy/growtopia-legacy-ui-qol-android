#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>
#include <string>
#include <string_view>

namespace classic_chat {

struct SpamSignals {
    bool definite = false;
    bool suspicious = false;
};

inline std::string plainChat(std::string_view text)
{
    std::string normalized;
    normalized.reserve(text.size());
    for (size_t index = 0; index < text.size(); ++index) {
        const auto ch = static_cast<unsigned char>(text[index]);
        if (ch == '`') {
            if (index + 1 < text.size()) ++index;
        } else if (std::isspace(ch)) {
            if (!normalized.empty() && normalized.back() != ' ') normalized.push_back(' ');
        } else {
            normalized.push_back(static_cast<char>(std::toupper(ch)));
        }
    }
    if (!normalized.empty() && normalized.back() == ' ') normalized.pop_back();
    return normalized;
}

inline bool chatWord(std::string_view text, std::string_view word)
{
    if (word.empty()) return false;
    const auto letterOrDigit = [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)); };
    for (size_t at = text.find(word); at != std::string_view::npos; at = text.find(word, at + word.size())) {
        if ((!letterOrDigit(word.front()) || at == 0 || !letterOrDigit(text[at - 1])) &&
            (!letterOrDigit(word.back()) || at + word.size() == text.size() ||
             !letterOrDigit(text[at + word.size()]))) return true;
    }
    return false;
}

inline bool hasPromotionLink(std::string_view text)
{
    if (text.find("HTTPS://") != text.npos || text.find("HTTP://") != text.npos) return true;
    constexpr std::array domains{".COM", ".NET", ".ORG", ".GG", ".IO"};
    for (const std::string_view suffix : domains) {
        if (const size_t dot = text.find(suffix); dot >= 3 && dot != text.npos &&
            std::isalnum(static_cast<unsigned char>(text[dot - 1])) &&
            (dot + suffix.size() == text.size() ||
                !std::isalnum(static_cast<unsigned char>(text[dot + suffix.size()])))) return true;
    }
    return false;
}

inline bool hasWorldRedirect(std::string_view text)
{
    const auto valid = [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)); };
    for (size_t split = text.find('='); split != text.npos; split = text.find('=', split + 1)) {
        size_t begin = split + 1;
        while (begin < text.size() && text[begin] == ' ') ++begin;
        size_t end = begin;
        while (end < text.size() && valid(text[end])) ++end;
        if (end - begin >= 4 && end - begin <= 24 &&
            std::any_of(text.begin() + begin, text.begin() + end, [](char ch) { return ch >= 'A' && ch <= 'Z'; })) {
            return true;
        }
    }
    return false;
}

inline bool chatIdentifier(char ch)
{
    return (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
}

inline bool casinoAlias(std::string_view token)
{
    if (token.size() < 3 || token.size() > 6) return false;
    std::array<char, 6> decoded{};
    std::transform(token.begin(), token.end(), decoded.begin(), [](char ch) {
        switch (ch) {
        case '0': return 'O';
        case '3': return 'E';
        case '4': return 'A';
        case '$': case '5': return 'S';
        case '1': return 'I';
        default: return ch;
        }
    });
    const std::string_view alias(decoded.data(), token.size());
    return alias == "CASINO" || alias == "CASLNO" || alias == "CSN" ||
        alias == "GAS" || alias == "REME";
}

inline std::vector<std::string> spamKeywords(std::string_view input)
{
    std::vector<std::string> keywords;
    while (!input.empty() && keywords.size() < 32) {
        const size_t end = input.find_first_of(",;\n");
        auto keyword = plainChat(input.substr(0, end));
        if (keyword.size() >= 2 && keyword.size() <= 40 &&
            std::any_of(keyword.begin(), keyword.end(), chatIdentifier) &&
            std::find(keywords.begin(), keywords.end(), keyword) == keywords.end()) {
            keywords.push_back(std::move(keyword));
        }
        if (end == input.npos) break;
        input.remove_prefix(end + 1);
    }
    return keywords;
}

inline std::string_view skipRedirectSpacing(std::string_view text)
{
    while (text.starts_with(' ')) text.remove_prefix(1);
    if (text.starts_with('.')) text.remove_prefix(1);
    while (text.starts_with(' ')) text.remove_prefix(1);
    return text;
}

inline bool redirectWithSingleDestination(std::string_view tail)
{
    if (!tail.starts_with('=')) return false;
    tail = skipRedirectSpacing(tail.substr(1));
    size_t length = 0;
    while (length < tail.size() && chatIdentifier(tail[length])) ++length;
    if (length < 4 || length > 24 ||
        std::none_of(tail.begin(), tail.begin() + length, [](char ch) { return ch >= 'A' && ch <= 'Z'; })) {
        return false;
    }
    const auto destination = tail.substr(0, length);
    const auto firstLetter = destination.find_first_not_of("0123456789");
    if (firstLetter > 0 && firstLetter != destination.npos) {
        const auto unit = destination.substr(firstLetter);
        constexpr std::array<std::string_view, 6> currency{"WL", "WLS", "DL", "DLS", "BGL", "BGLS"};
        if (std::find(currency.begin(), currency.end(), unit) != currency.end()) return false;
    }
    return tail.substr(length).find_first_not_of(" .!?>") == tail.npos;
}

inline bool commonTradeWord(std::string_view word)
{
    const auto lastLetter = word.find_last_not_of(" .=");
    if (lastLetter != word.npos) word = word.substr(0, lastLetter + 1);
    constexpr std::array<std::string_view, 15> common{
        "WL", "WLS", "DL", "DLS", "BGL", "BGLS", "GEMS", "PRICE",
        "BUY", "SELL", "TRADE", "GO", "G0", "WORLD", "GAS",
    };
    return std::find(common.begin(), common.end(), word) != common.end();
}

inline SpamSignals classifyChat(std::string_view text, const std::vector<std::string>& keywords = {})
{
    const auto has = [text](std::string_view word) { return chatWord(text, word); };
    bool casino = false, shorthandRedirect = false, weakRedirect = false;
    for (size_t at = 0; at < text.size();) {
        if (!chatIdentifier(text[at]) && text[at] != '$') {
            ++at;
            continue;
        }
        const size_t begin = at++;
        while (at < text.size() && (chatIdentifier(text[at]) || text[at] == '$')) ++at;
        const auto token = text.substr(begin, at - begin);
        const auto tail = skipRedirectSpacing(text.substr(at));
        const bool alias = casinoAlias(token);
        casino |= alias && !commonTradeWord(token);
        const bool tableShorthand = token == "BJ" || token == "BEJE" || token == "QQ" || token == "PP";
        shorthandRedirect |= (((alias && !commonTradeWord(token)) || tableShorthand) &&
            tail.starts_with("=")) ||
            (tableShorthand && begin == 0 && text.substr(at) == ".");
        weakRedirect |= commonTradeWord(token) && redirectWithSingleDestination(tail);
    }
    const bool instruction = has("GO") || has("GOO") || has("JOIN") || has("VISIT") || has("WORLD");
    const bool wager = has("MIN") && (has("WL") || has("DL") || has("BGL"));
    const bool giveaway = has("FREE") && (has("GET") || has("CLAIM") || has("GIVEAWAY"));
    const bool redirect = hasWorldRedirect(text);
    const bool link = hasPromotionLink(text);
    const bool definite = (link && giveaway && (instruction || has("CLICK") || has("SITE"))) ||
        (redirect && (shorthandRedirect || (casino && (wager || instruction))));
    const bool keyword = std::any_of(keywords.begin(), keywords.end(), [&](std::string_view word) {
        return !commonTradeWord(word) && has(word);
    });
    return {definite, definite || keyword || shorthandRedirect || casino || weakRedirect ||
        (giveaway && (link || instruction))};
}

struct ChatSender {
    std::string_view name;
    std::string_view body;
};

inline ChatSender splitChatSender(std::string_view text)
{
    const size_t open = text.find('<');
    if (open == text.npos || open > 24) return {{}, text};
    const size_t start = open + 1;
    const size_t end = text.find_first_of(" >", start);
    if (end == text.npos || end == start || end - start > 24) return {{}, text};
    auto name = text.substr(start, end - start);
    if (name.starts_with('@')) name.remove_prefix(1);
    if (name.empty()) return {{}, text};
    if (!std::all_of(name.begin(), name.end(), chatIdentifier)) return {{}, text};
    auto body = text.substr(end + 1);
    if (text[end] == ' ' && body.ends_with('>')) body.remove_suffix(1);
    else if (text[end] != '>') return {{}, text};
    while (body.starts_with(' ')) body.remove_prefix(1);
    return {name, body};
}

class SpamMutes {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    enum class Feed { Log, Bubble };

    bool muted(const std::string& sender, Time now) const
    {
        const std::lock_guard lock(mutex_);
        const auto entry = senders_.find(sender);
        return entry != senders_.end() && now < entry->second.mutedUntil;
    }

    void observe(std::string_view sender, bool suspicious, Feed feed, Time now)
    {
        if (sender.empty()) return;
        const std::lock_guard lock(mutex_);
        const std::string key(sender);
        auto entry = senders_.find(key);
        if (entry == senders_.end()) {
            if (!suspicious) return;
            if (senders_.size() >= 512) {
                std::erase_if(senders_, [now](const auto& tracked) {
                    return now >= tracked.second.mutedUntil &&
                        now - tracked.second.lastSeen >= std::chrono::minutes(2);
                });
                if (senders_.size() >= 512) return;
            }
            entry = senders_.try_emplace(key).first;
        }
        auto& state = entry->second;
        if (now < state.mutedUntil) return;
        auto& streak = state.feeds[static_cast<size_t>(feed)];
        if (!suspicious || now - streak.last >= std::chrono::minutes(2)) streak.count = 0;
        streak.last = state.lastSeen = now;
        if (suspicious && ++streak.count >= 3) {
            state.mutedUntil = now + std::chrono::minutes(60);
            state.feeds = {};
            revision_.fetch_add(1, std::memory_order_relaxed);
        }
    }

    uint64_t revision() const { return revision_.load(std::memory_order_relaxed); }

    void clear()
    {
        const std::lock_guard lock(mutex_);
        senders_.clear();
        revision_.fetch_add(1, std::memory_order_relaxed);
    }

private:
    struct Streak { Time last{}; unsigned count = 0; };
    struct SenderState { std::array<Streak, 2> feeds{}; Time mutedUntil{}, lastSeen{}; };
    std::atomic<uint64_t> revision_{0};
    mutable std::mutex mutex_;
    std::unordered_map<std::string, SenderState> senders_;
};

}  // namespace classic_chat
