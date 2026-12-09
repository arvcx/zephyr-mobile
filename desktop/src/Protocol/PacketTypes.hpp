#pragma once

// Protocol level enumerations and helpers.
//
// Everything in this header is shared by the proxy and the bot engine: there is
// exactly one protocol implementation in Zephyr (architecture rule 3).

#include <cstdint>
#include <string>
#include <string_view>

#include <cstddef>

#include "Core/Error.hpp"

namespace zephyr::protocol {

// The protocol layer reports failures with the same typed values as the rest of
// the engine; the aliases keep call sites short.
using core::Error;
using core::ErrorCode;
using core::Result;
using core::Severity;
using core::Status;

/// 32 bit outer message type. Every frame the game sends starts with one of
/// these as a little endian u32.
using NetId = uint32_t;

/// The outer frame types the game actually uses.
///
/// There is no long list of "net ids" at this level. The earlier Zephyr table
/// invented fifty of them, which is why nothing ever interoperated: the real
/// protocol has exactly these six, and everything else is either a payload of
/// one of them or lives inside a GameUpdatePacket. Read out of GrowNest
/// (`src/protocol/packet.rs` lines 5-10) and confirmed by GTPS, which writes
/// `binary.LittleEndian.PutUint32(pkt[0:], 4)` for a game update packet.
namespace netid {
inline constexpr NetId ServerHello = 1;  ///< Server greets; carries a variant list.
inline constexpr NetId Text = 2;          ///< NUL terminated pipe format text.
inline constexpr NetId GameMessage = 3;   ///< NUL terminated pipe format text.
inline constexpr NetId GameUpdatePacket = 4;  ///< Fixed 56 byte header + extra_data.
inline constexpr NetId Track = 6;         ///< NUL terminated text.
inline constexpr NetId ClientLogRequest = 7;  ///< NUL terminated text.
} // namespace netid

/// Names carried by the first variant of a `CallFunction` game update
/// (packetType::kCallFunction). These are the game's own strings, so they are
/// spelled exactly as they arrive.
///
/// This is where events like "a player joined" actually live. They are *not*
/// outer frame types: the earlier Zephyr code treated them as such and would
/// never have matched a real packet.
namespace callFunction {

// -- Names verified in GrowNest src/bot/core.rs::on_call_function ---------------
//
// This is the complete set that reference decodes. Anything else it sees lands
// in its `_ => {}` arm, which is the correct behaviour for a name we do not
// know: the packet is real, we just do not act on it.

// The server's redirect to a door. Arrives instead of accepting the login.
inline constexpr const char* kOnSendToServer = "OnSendToServer";
// The login acceptance. This is the "login accepted packet" the wire format
// does not have as a frame type: it is a CallFunction, and its name is
// deliberately obfuscated. `action|enter_game` is the only correct answer.
inline constexpr const char* kLogonAccepted = "OnSuperMainStartAcceptLogonHrdxs47254722215a";
// A player (or the local player) entered the world. `type|local` marks us.
inline constexpr const char* kOnSpawn = "OnSpawn";
// A player left.
inline constexpr const char* kOnRemove = "OnRemove";
// The server's authoritative position, sent when it corrects ours.
inline constexpr const char* kOnSetPos = "OnSetPos";
// Server chat and console output, also how refusals are reported.
inline constexpr const char* kOnConsoleMessage = "OnConsoleMessage";
// The server asking a question. Answered with `action|dialog_return`; the
// answer names the button's *label* (`buttonClicked|acceptlock`), not its id.
// Parsed by Bot::recordDialog, replied to with Bot::dialogReturn.
inline constexpr const char* kOnDialogRequest = "OnDialogRequest";
// Coins and gems.
inline constexpr const char* kOnSetBux = "OnSetBux";
// Sent when the world wants picking. Answering it is what `quit_to_exit` is for.
inline constexpr const char* kOnRequestWorldSelectMenu = "OnRequestWorldSelectMenu";
// Clothing/appearance of a player (including the local player). The `avatar`
// pipe map it carries is what the world renderer draws.
inline constexpr const char* kOnSetClothing = "OnSetClothing";
// A player's chat bubble text, short lived.
inline constexpr const char* kOnTalkBubble = "OnTalkBubble";
// Currency and account fields pushed on entering a world.
inline constexpr const char* kOnSetPearl = "OnSetPearl";
inline constexpr const char* kOnSetVouchers = "OnSetVouchers";
// A player's name or country changed.
inline constexpr const char* kOnNameChanged = "OnNameChanged";
inline constexpr const char* kOnCountryState = "OnCountryState";
// The server telling the session its own GrowID. An ltoken login authenticated
// as a token rather than a name, so this is the only place that name arrives.
// Only the client reads it: nothing is sent back (Mori core.rs, nxrth
// bot_handlers.cpp and GTBot-JS client.js all do exactly that).
inline constexpr const char* kSetHasGrowID = "SetHasGrowID";
// The server flagging this session as being in the first-time-user experience.
// A fresh account gets it on the way into its tutorial world (live capture
// 2026-10-30: it arrives right after `action|enter_game`, before the map).
inline constexpr const char* kFTUESetBeginingState = "FTUESetBeginingState";
inline constexpr const char* kShowStartFTUEPopup = "ShowStartFTUEPopup";
inline constexpr const char* kOnFtueButtonDataSet = "OnFtueButtonDataSet";
// An RML UI push rather than a pipe-map dialog: the tutorial's Seed Diary
// arrives as `OnDialogRequestRML "show_seed_diary_ui"` (capture 2026-10-30).
// The pipe dialogs still come as OnDialogRequest.
inline constexpr const char* kOnDialogRequestRML = "OnDialogRequestRML";

} // namespace callFunction

/// Human readable name for an outer message type. Unknown ids render as
/// "MSG_<n>".
std::string netIdName(NetId id);

/// Upper bound for a single unencrypted frame (32 MiB). Anything larger is
/// rejected before a single byte is allocated.
inline constexpr uint32_t kMaxPacketSize = 32u * 1024u * 1024u;
/// Upper bound for a single variant string.
inline constexpr size_t kMaxStringLength = 64u * 1024u;

} // namespace zephyr::protocol
