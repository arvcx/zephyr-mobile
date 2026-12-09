#pragma once

// Parser for the account .txt files the Switch page accepts (dropped from
// Explorer, or chosen through the file picker).
//
// One entry per line:
//   name|ltoken          a token login; the name is the bot's label
//   name|MAC:RID:WK:TOKEN a compact seller/provider token
//   user|password        a legacy (or Google-labelled) password login
//   <bare ltoken>        a token login the importer names token_bot / token_botN
//
// Blank lines and lines starting with '#' or '//' are ignored. The separator is
// '|' on purpose: a real ltoken can itself carry pipes (`token|rid|mac|wk`), so
// the split is at the first one and everything after it is the secret.
//
// The parser is a pure function of its input so UITests can pin the line rules
// without a window, a bot manager or SecureStorage.

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace zephyr::ui {

struct FileAccount {
    /// The label the file gives the account. Empty only for a bare token.
    std::string name;
    /// Non-empty when the entry signs in with an ltoken.
    std::string ltoken;
    /// Non-empty when the entry signs in with a password.
    std::string username;
    std::string password;

    [[nodiscard]] bool isToken() const { return !ltoken.empty(); }
};

struct AccountFile {
    std::vector<FileAccount> accounts;
    /// 1-based line numbers that were not a recognisable entry.
    std::vector<std::size_t> rejectedLines;
};

/// A secret at least this long, with no whitespace, is read as an ltoken rather
/// than a password. Growtopia's password cap is far below it, so a `user|pw`
/// line cannot be mistaken for a token by accident.
constexpr std::size_t kLtokenMinLength = 32;

AccountFile parseAccountFile(std::string_view text);
AccountFile parseBulkTokens(std::string_view text);

} // namespace zephyr::ui
