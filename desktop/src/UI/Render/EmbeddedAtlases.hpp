#pragma once

// The tile atlases compiled into the executable.
//
// The shipped artifact is a single Zephyr.exe with no `assets/` folder beside
// it, so a machine with no Growtopia install and no network would otherwise draw
// every tile as a flat id block. `tiles_page1.rttex` .. `tiles_page18.rttex` are
// carried as RCDATA resources alongside the seed and base avatar atlases
// (see vs/ZephyrAtlases.rc), so a standalone exe can render them.
//
// The read is Win32 `FindResource`, so this lives in the UI layer beside the
// cache that consumes it rather than in the game layer: the engine target stays
// free of resource lookups and of anything that only makes sense for the app.
// `AssetLocator` deliberately does not know about these -- a resource has no
// path, and `resolvePath` has to keep answering "where on disk was this sought".

#include <cstddef>
#include <span>
#include <string>

#include "Game/Render/Rttex.hpp"

namespace zephyr::ui {

/// The page numbers that are compiled in. The official host publishes exactly
/// these today; both ends of the range are part of the resource names.
inline constexpr int kEmbeddedTilePageFirst = 1;
inline constexpr int kEmbeddedTilePageLast = 18;

/// True when `name` (e.g. "tiles_page1.rttex") names a compiled-in atlas.
/// Anything else -- another page number, another file entirely, a path -- is not
/// embedded and has to come from disk or the downloader.
[[nodiscard]] bool isEmbeddedAtlas(const std::string& name);

/// How many atlases this executable carries. Zero on a build without them, which
/// is what keeps the "no atlases" screens honest there.
[[nodiscard]] size_t embeddedAtlasCount() noexcept;

/// Borrows the bytes of an embedded atlas. The pointer lives in the module's
/// mapped image, so it is valid for the whole process and must never be freed.
/// Returns false when the name is not embedded or the resource is absent from
/// this executable, so a caller can fall through to its own not-found path.
[[nodiscard]] bool loadEmbeddedAtlas(const std::string& name, std::span<const uint8_t>& out);

} // namespace zephyr::ui
