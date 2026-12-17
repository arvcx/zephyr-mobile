#include "Game/Render/AssetLocator.hpp"

#include <cstdlib>
#include <filesystem>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace zephyr::game {

namespace {

namespace fs = std::filesystem;

/// The item catalogue sits beside the atlases.
constexpr const char* kCacheSubdir = "cache";
constexpr const char* kItemsFile = "items.dat";
constexpr const char* kAtlasSuffix = ".rttex";

/// Reads an environment variable, returning empty when it is unset or blank.
std::string env(const char* name) {
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0') {
        return {};
    }
    return value;
}

std::string join(std::initializer_list<const char*> parts) {
    fs::path path;
    for (const char* part : parts) {
        path /= part;
    }
    return path.string();
}

size_t countAtlases(const fs::path& directory) {
    std::error_code error;
    size_t count = 0;
    // Iterating by hand rather than with a range-for so a permission error on
    // one entry cannot throw out of a function that reports a value.
    fs::directory_iterator it(directory, fs::directory_options::skip_permission_denied, error);
    if (error) {
        return 0;
    }
    const fs::directory_iterator end;
    for (; it != end; it.increment(error)) {
        if (error) {
            break;
        }
        std::string name = it->path().filename().string();
        if (name.size() > 6 && name.compare(name.size() - 6, 6, kAtlasSuffix) == 0) {
            ++count;
        }
    }
    return count;
}

} // namespace

std::string executableDirectory() {
    std::string path;
    char buffer[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameA(nullptr, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return {};
    }
    path.assign(buffer, length);
    // The directory, not the file. A bare name with no separator means the
    // executable was reached without a path, so there is nothing to return.
    const size_t slash = path.find_last_of("/\\");
    if (slash == std::string::npos) {
        return {};
    }
    return path.substr(0, slash);
}

AssetProbe probeAssetRoot(const std::string& root) {
    AssetProbe probe;
    probe.root = root;
    if (root.empty()) {
        return probe;
    }

    std::error_code error;
    const fs::path base(root);
    if (!fs::is_directory(base, error)) {
        return probe;
    }

    // items.dat lives at cache/items.dat in a full install, or as a bare
    // items.dat when the assets are laid out beside the exe (the shipped layout,
    // so a buyer with no Growtopia install still gets real sprites).
    const fs::path cached = base / kCacheSubdir / kItemsFile;
    if (fs::is_regular_file(cached, error)) {
        probe.itemsPath = cached.string();
    } else {
        error.clear();
        const fs::path direct = base / kItemsFile;
        if (fs::is_regular_file(direct, error)) {
            probe.itemsPath = direct.string();
        }
    }

    // Atlases: the unpacked `game/` directory holds the full sprite set (863
    // files on a real install), while `cache/game/` only holds what the client
    // downloaded so far (often a dozen). The full set wants to win, so `game/`
    // is probed first, then `cache/game/`, then a flat `cache/` (where Zephyr's
    // own downloader drops the `.rttex` files), then the root itself.
    const fs::path gameAtlas = base / "game";
    const fs::path cachedGameAtlas = base / kCacheSubdir / "game";
    const fs::path cacheAtlas = base / kCacheSubdir;
    for (const fs::path& candidate : {gameAtlas, cachedGameAtlas, cacheAtlas, base}) {
        error.clear();
        if (fs::is_directory(candidate, error) && countAtlases(candidate.string()) > 0) {
            probe.atlasDir = candidate.string();
            probe.atlasCount = countAtlases(probe.atlasDir);
            break;
        }
    }
    return probe;
}

std::string findAtlasFile(const std::string& root, const std::string& fileName) {
    if (root.empty() || fileName.empty()) {
        return {};
    }
    const fs::path base(root);
    for (const auto& directory : {base / "cache" / "game", base / "game", base,
                                  base / "cache"}) {
        const fs::path path = directory / fileName;
        std::error_code error;
        if (fs::is_regular_file(path, error)) {
            return path.string();
        }
    }
    return {};
}

std::vector<std::string> candidateAssetRoots() {
    std::vector<std::string> candidates;
    const auto add = [&candidates](const std::string& path) {
        if (!path.empty()) {
            candidates.push_back(path);
        }
    };

    // The folder the executable lives in wins, so a portable layout of
    // `Zephyr.exe` + `items.dat` in one directory is used with no
    // configuration and is not overridden by a Growtopia install elsewhere on
    // the machine (PRD2 F-1: the exe's location is the root).
    add(executableDirectory());

    // Windows: the client installs under LocalAppData.
    const std::string localAppData = env("LOCALAPPDATA");
    if (!localAppData.empty()) {
        add(join({localAppData.c_str(), "Growtopia"}));
        add(join({localAppData.c_str(), "..", "Growtopia"}));
    }

    // Wine keeps the same Windows layout inside the prefix, and the prefix is
    // named after whoever made it, so it has to be discovered rather than
    // hard coded. A prefix directory is a dot directory called .wine...
    const std::string home = env("HOME");
    if (!home.empty()) {
        std::error_code error;
        fs::directory_iterator prefixes(home, fs::directory_options::skip_permission_denied, error);
        if (!error) {
            const fs::directory_iterator end;
            for (; prefixes != end; prefixes.increment(error)) {
                if (error) {
                    break;
                }
                const std::string name = prefixes->path().filename().string();
                if (name.rfind(".wine", 0) != 0 || !prefixes->is_directory(error)) {
                    continue;
                }
                // <prefix>/drive_c/users/<user>/AppData/Local/Growtopia
                const fs::path users = prefixes->path() / "drive_c" / "users";
                std::error_code userError;
                fs::directory_iterator accounts(users, fs::directory_options::skip_permission_denied,
                                               userError);
                if (userError) {
                    continue;
                }
                const fs::directory_iterator userEnd;
                for (; accounts != userEnd; accounts.increment(userError)) {
                    if (userError) {
                        break;
                    }
                    add((accounts->path() / "AppData" / "Local" / "Growtopia").string());
                }
            }
        }

        // Linux native layout, and the flat directory some users keep.
        add(join({home.c_str(), ".local", "share", "Growtopia"}));
        add(join({home.c_str(), "Growtopia"}));
        add(join({home.c_str(), ".growtopia"}));
    }

    // XDG data home, when it is not the default already covered above.
    const std::string xdgDataHome = env("XDG_DATA_HOME");
    if (!xdgDataHome.empty()) {
        add(join({xdgDataHome.c_str(), "Growtopia"}));
    }

    // macOS.
    if (!home.empty()) {
        add(join({home.c_str(), "Library", "Application Support", "Growtopia"}));
    }
    return candidates;
}

AssetProbe resolveAssetRoot(const std::string& configured) {
    // A configured root always wins when it holds game data, so pointing the
    // renderer at a second install cannot be overridden by auto-detection.
    if (!configured.empty()) {
        AssetProbe probe = probeAssetRoot(configured);
        if (probe.usable()) {
            return probe;
        }
    }
    for (const std::string& candidate : candidateAssetRoots()) {
        AssetProbe probe = probeAssetRoot(candidate);
        if (probe.usable()) {
            return probe;
        }
    }
    return AssetProbe{};
}

} // namespace zephyr::game
