#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <string_view>

namespace classic_chat {

inline size_t prefixStart(std::string_view line)
{
    size_t offset = 0;
    bool skippedTimestamp = false;
    const auto digit = [](char ch) { return ch >= '0' && ch <= '9'; };
    while (offset < line.size()) {
        if (line[offset] == ' ') {
            ++offset;
        } else if (line[offset] == '`' && offset + 1 < line.size()) {
            offset += 2;
        } else {
            if (skippedTimestamp) break;
            const bool bracketed = line[offset] == '[';
            const size_t start = offset + (bracketed ? 1 : 0);
            if (start + 5 >= line.size() || !digit(line[start]) || !digit(line[start + 1]) ||
                line[start + 2] != ':' || !digit(line[start + 3]) || !digit(line[start + 4])) break;
            size_t end = start + 5;
            if (end + 3 < line.size() && line[end] == ':' && digit(line[end + 1]) &&
                digit(line[end + 2])) end += 3;
            if (bracketed ? line[end] != ']' : line[end] != ' ') break;
            offset = end + (bracketed ? 1 : 0);
            skippedTimestamp = true;
        }
    }
    return offset;
}

inline bool isSystemLine(std::string_view line)
{
    const auto body = line.substr(prefixStart(line));
    return body.starts_with("[\xc4\xb9]") || body.starts_with("[SYSTEM]") || body.starts_with("[S]");
}

inline bool repeatedSystemLine(std::string_view previous, std::string_view current)
{
    return previous == current && isSystemLine(current);
}

inline bool isChannelPrefix(std::string_view channel)
{
    constexpr std::array<std::string_view, 14> channels{
        "[]", "[W]", "[S]", "[P]", "[C]", "[BC]", "[SB]", "[MSG]",
        "[\xc4\xb9]", "[\xc4\xba]", "[WORLD]", "[PRIVATE]", "[SYSTEM]", "[CUSTOM]",
    };
    for (const auto known : channels) {
        if (known == channel) return true;
    }
    return false;
}

inline void replaceDisplayedAccount(std::string& line, std::string_view account, std::string_view alias)
{
    if (account.empty()) return;
    const auto accountChar = [](char ch) {
        return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
            (ch >= '0' && ch <= '9') || ch == '_';
    };
    const auto upper = [](char ch) { return (ch >= 'a' && ch <= 'z') ? ch - ('a' - 'A') : ch; };
    for (size_t start = 0; start + account.size() <= line.size();) {
        if (line[start] == '`' && start + 1 < line.size()) {
            start += 2;
            continue;
        }
        const size_t end = start + account.size();
        const bool colorBefore = start >= 2 && line[start - 2] == '`';
        if ((!start || colorBefore || !accountChar(line[start - 1])) &&
            (end == line.size() || !accountChar(line[end])) &&
            std::equal(account.begin(), account.end(), line.begin() + start,
                [upper](char a, char b) { return upper(a) == upper(b); })) {
            line.replace(start, account.size(), alias);
            start += alias.size();
        } else {
            ++start;
        }
    }
}

inline void stripChatDecoration(std::string& line, bool hideLabel, bool hideIcon)
{
    const auto start = prefixStart(line);
    if (start >= line.size() || line[start] != '[') return;
    const auto end = line.find(']', start);
    if (end == line.npos || end - start > 9) return;
    const auto prefix = std::string_view(line).substr(start, end + 1 - start);
    if (hideLabel && isChannelPrefix(prefix)) {
        line.erase(start, prefix.size());
    } else if (hideIcon && (prefix == "[\xc4\xb9]" || prefix == "[\xc4\xba]")) {
        // A System or Broadcast icon occupies just the inside of the label.
        line.erase(start + 1, prefix.size() - 2);
    }
}

inline std::string chatReplayKey(std::string_view line)
{
    // Native console copies can add a timestamp, a channel icon or formatting
    // codes when they replay a row after a refresh.
    line.remove_prefix(prefixStart(line));
    while (line.starts_with('[')) {
        const auto end = line.find(']');
        if (end == line.npos || !isChannelPrefix(line.substr(0, end + 1))) break;
        line.remove_prefix(end + 1);
        line.remove_prefix(prefixStart(line));
    }

    std::string key;
    key.reserve(line.size());
    bool separated = false;
    for (size_t index = 0; index < line.size(); ++index) {
        const auto ch = static_cast<unsigned char>(line[index]);
        if (ch == '`' && index + 1 < line.size()) {
            ++index;
        } else if (std::isspace(ch)) {
            separated = !key.empty();
        } else {
            if (separated) key.push_back(' ');
            key.push_back(static_cast<char>(ch));
            separated = false;
        }
    }
    return key;
}

}  // namespace classic_chat
