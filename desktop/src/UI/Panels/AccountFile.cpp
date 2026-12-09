#include "UI/Panels/AccountFile.hpp"

#include <algorithm>
#include <cctype>
#include <string>

#include "Bot/ProviderToken.hpp"

namespace zephyr::ui {

namespace {

std::string_view trim(std::string_view text) {
    size_t first = 0;
    while (first < text.size() && (text[first] == ' ' || text[first] == '\t')) {
        ++first;
    }
    size_t last = text.size();
    while (last > first && (text[last - 1] == ' ' || text[last - 1] == '\t')) {
        --last;
    }
    return text.substr(first, last - first);
}

bool looksLikeLtoken(std::string_view secret) {
    if (secret.size() < kLtokenMinLength) {
        return false;
    }
    for (const char c : secret) {
        if (std::isspace(static_cast<unsigned char>(c)) != 0) {
            return false;
        }
    }
    return true;
}

bool isComment(std::string_view line) {
    if (line.empty()) {
        return false;
    }
    if (line[0] == '#') {
        return true;
    }
    return line.size() >= 2 && line[0] == '/' && line[1] == '/';
}

bool parseBulkToken(std::string_view value, FileAccount& account) {
    if (bot::looksLikeProviderToken(value)) {
        bot::BotCredentials credentials;
        if (!bot::parseProviderToken(value, credentials)) return false;
        account.name = credentials.provider.name;
        account.ltoken = bot::canonicalProviderRecord(credentials.provider);
        return true;
    }
    const auto bar = value.find('|');
    const bool valid = bar == std::string_view::npos
        ? value.find_first_of(":;") == std::string_view::npos && looksLikeLtoken(value)
        : looksLikeLtoken(value.substr(0, bar)) &&
          value.find("||") == std::string_view::npos && value.back() != '|' &&
          std::count(value.begin(), value.end(), '|') == 3 && looksLikeLtoken(value);
    if (valid) account.ltoken = value;
    return valid;
}

AccountFile parseLines(std::string_view text, bool tokensOnly) {
    AccountFile out;
    std::size_t lineNumber = 0;
    std::size_t cursor = 0;
    // The `<` rather than `<=` matters: a trailing newline is not an empty last
    // line, and the loop still handles a final line with no newline at all.
    while (cursor < text.size()) {
        const std::size_t newline = text.find('\n', cursor);
        std::string_view line =
            newline == std::string_view::npos ? text.substr(cursor)
                                              : text.substr(cursor, newline - cursor);
        cursor = newline == std::string_view::npos ? text.size() : newline + 1;
        ++lineNumber;

        // A file authored on Windows carries CR before every LF; leaving it on
        // the password makes the stored secret one byte longer than the user's.
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        line = trim(line);
        if (lineNumber == 1 && line.starts_with("\xEF\xBB\xBF")) line = trim(line.substr(3));
        if (line.empty() || isComment(line)) {
            continue;
        }

        const std::size_t bar = line.find('|');
        if (tokensOnly) {
            FileAccount account;
            const auto name = trim(line.substr(0, bar));
            const auto token = bar == std::string_view::npos ? std::string_view{}
                                                           : trim(line.substr(bar + 1));
            const bool hasName = !name.empty() && name.size() <= 254 &&
                                 name.find_first_of(":;\t") == std::string_view::npos &&
                                 (name.find('@') != std::string_view::npos || !looksLikeLtoken(name));
            const auto firstField = token.substr(0, token.find('|'));
            // Keyed provider parsing can ignore an unkeyed prefix. Preserve
            // that prefix as the explicit name if the remainder is valid.
            if (hasName && firstField.find(':') != std::string_view::npos && parseBulkToken(token, account)) {
                account.name = name;
            } else if (!parseBulkToken(line, account) && hasName && parseBulkToken(token, account)) {
                account.name = name;
            }
            if (account.isToken()) out.accounts.push_back(std::move(account));
            else out.rejectedLines.push_back(lineNumber);
            continue;
        }
        if (bar == std::string_view::npos) {
            if (looksLikeLtoken(line)) {
                FileAccount account;
                account.ltoken = std::string(line);
                out.accounts.push_back(std::move(account));
            } else {
                out.rejectedLines.push_back(lineNumber);
            }
            continue;
        }

        const std::string_view name = trim(line.substr(0, bar));
        const std::string_view secret = trim(line.substr(bar + 1));
        if (name.empty() || secret.empty()) {
            out.rejectedLines.push_back(lineNumber);
            continue;
        }

        FileAccount account;
        account.name = std::string(name);
        if (secret.find('|') != std::string_view::npos || looksLikeLtoken(secret)) {
            account.ltoken = std::string(secret);
        } else {
            account.username = std::string(name);
            account.password = std::string(secret);
        }
        out.accounts.push_back(std::move(account));
    }
    return out;
}

} // namespace

AccountFile parseAccountFile(std::string_view text) {
    return parseLines(text, false);
}

AccountFile parseBulkTokens(std::string_view text) {
    return parseLines(text, true);
}

} // namespace zephyr::ui
