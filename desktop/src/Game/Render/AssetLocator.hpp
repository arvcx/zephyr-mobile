#pragma once

// Locating the game's own asset files.
//
// The renderer needs two things off disk that this repository deliberately does
// not ship: the real `items.dat` and the real `.rttex` sprite atlases. Both live
// in the client's install directory, so the first job of any renderer start is
// to find that directory and say honestly whether it was found.
//
// This is the game layer rather than the UI layer on purpose: it is plain
// filesystem logic with no ImGui and no OpenGL, so it is covered by the engine
// tests, which is the only kind of coverage this project has for anything but
// Core (see AGENTS.md 1).
//
// Nothing here invents a path. Every candidate is probed and only a directory
// that really contains game data is ever returned.

#include <cstddef>
#include <string>
#include <vector>

namespace zephyr::game {

/// What one candidate directory actually contains. Every field is a real
/// observation: a path is either there or it is not.
struct AssetProbe {
    /// The directory that was probed, echoed back for the diagnostics line.
    std::string root;
    /// The `items.dat` inside it, empty when there is none.
    std::string itemsPath;
    /// Directory holding `.rttex` files, empty when there is none.
    std::string atlasDir;
    /// How many `.rttex` files the atlas directory really holds.
    size_t atlasCount = 0;
    /// How many `items.dat` records the file yielded, 0 when it could not be
    /// read. Recorded by the caller that loads it, not here.
    size_t itemCount = 0;

    /// True when the directory carries at least one piece of usable game data.
    /// A directory with an `items.dat` but no atlases is still worth using: the
    /// tile inspector and the tooltips need item names, and the canvas will
    /// honestly draw id blocks until the atlases arrive.
    [[nodiscard]] bool usable() const noexcept { return !itemsPath.empty() || atlasCount > 0; }

    /// True when sprites can actually be drawn. Without an atlas the renderer
    /// falls back to flat blocks carrying the real item id.
    [[nodiscard]] bool hasAtlases() const noexcept { return atlasCount > 0; }
};

/// Probes one directory. Returns an unusable probe for a path that does not
/// exist rather than reporting an error, because a missing candidate is the
/// normal case and not a failure.
[[nodiscard]] AssetProbe probeAssetRoot(const std::string& root);

/// Resolves one atlas in the downloaded, installed, or flat asset layout.
[[nodiscard]] std::string findAtlasFile(const std::string& root, const std::string& fileName);

/// The directory the running executable lives in, or an empty string when it
/// cannot be determined. This is the portable-install location: an `items.dat`
/// dropped next to `Zephyr.exe` is read without any configuration, which is the
/// layout the product is shipped in.
[[nodiscard]] std::string executableDirectory();

/// The roots to try, in order, when nothing is configured. Only paths that the
/// platform actually uses for a Growtopia install are listed; there is no
/// speculative directory and no scan of the whole filesystem.
///
/// The executable's own directory comes first, so a folder holding `Zephyr.exe`
/// and `items.dat` wins over any Growtopia install found on the machine.
///
/// On Linux this includes the Wine prefix layout, which is where the client
/// lives on a machine running it under Wine.
[[nodiscard]] std::vector<std::string> candidateAssetRoots();

/// Picks the asset root to use.
///
/// `configured` is tried first and wins if it is usable, so a user pointing at a
/// particular install always gets that one. Otherwise the candidates are probed
/// in order and the first usable one wins. Returns an empty `root` when nothing
/// usable was found, so the caller can report that honestly instead of falling
/// back to a directory that does not hold the game.
[[nodiscard]] AssetProbe resolveAssetRoot(const std::string& configured = {});

} // namespace zephyr::game
