#pragma once

// Recovers the refresh token a Growtopia mobile install keeps on disk.
//
// Why this exists: an Android install writes `save.dat` under
// `/sdcard/Android/data/com.rtsoft.growtopia/files/`, and it is readable
// *without root*. That file carries the account's `Token`, and that token is
// what `/player/growid/checktoken` accepts as `refreshToken` — so a user who can
// copy one file off their phone gets a bot without ever handing this program
// their password.
//
// The format is not documented by anyone and it is not a clean serialisation.
// Each field is stored as the field name, a run of small bytes, a little-endian
// uint32 length, then the value. The name and the length are separated by an
// unknown number of flag bytes, which is why the scan tries a small window
// rather than trusting a fixed offset.
//
// Reference for the shape: lucifer-linux `lucifer/ltoken.py::token_dari_savedat`
// (MIT), whose claim that the value is unencrypted was cross-checked against
// this project's own container layout. What is *not* established here is that
// the server accepts a given token; that needs a live account, so this parser
// only promises to find the bytes a phone wrote.

#include <cstddef>
#include <string>
#include <string_view>

namespace zephyr::bot {

/// True when `blob` contains a `Token` field whose length prefix falls in a
/// plausible range for a refresh token.
[[nodiscard]] bool looksLikeSaveDat(std::string_view blob);

/// Returns the refresh token stored in a `save.dat` image, or an empty string
/// when the field is absent or its length does not parse.
///
/// `FCMToken` is skipped: it contains the substring `Token` and would otherwise
/// win the scan, and it is a notification registration, not a credential.
[[nodiscard]] std::string refreshTokenFromSaveDat(std::string_view blob);

} // namespace zephyr::bot
