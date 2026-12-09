#pragma once

// Compiled-in Discord Rich Presence identity.
//
// The application id is intentionally a constant, not a config key: presence is
// part of the product (it advertises Zephyr on the user's Discord profile), so
// it is on for everyone and cannot be turned off or pointed at someone else's
// app by editing a file. Changing it is a code change, which is the point.
//
// The application this id belongs to was registered at
// discord.com/developers/applications. Its Rich Presence art asset must carry
// the key named by kDiscordLargeImageKey ("zephyr").

namespace zephyr::core::discord {

/// Zephyr's Discord Application ID.
inline constexpr const char* kApplicationId = "1559530499343650878";

/// Art-asset key uploaded under Rich Presence -> Art Assets.
inline constexpr const char* kLargeImageKey = "zephyr";

/// Where the presence button sends people: the Discord invite, direct rather
/// than through a URL shortener, so it survives the shortener being rate-limited
/// or gone and reads as a Discord link at a glance.
inline constexpr const char* kInviteUrl = "https://discord.gg/GUZtptNGkw";

} // namespace zephyr::core::discord
