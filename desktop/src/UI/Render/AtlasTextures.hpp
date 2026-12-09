#pragma once

// GPU side atlas cache.
//
// The decoder lives in the game layer and is covered by the engine tests; this
// is only the part that cannot be tested headlessly: uploading decoded pixels as
// D3D11 textures and handing their shader resource views to ImGui.
//
// Decoding a 1024x1024 atlas costs a few milliseconds, so a world that touches
// half a dozen atlases would hitch every frame if they were all loaded at once.
// Instead each atlas is queued and at most a couple are decoded per frame; the
// caller sees a "not ready" texture and draws a real placeholder meanwhile.
//
// Entries are evicted least recently used once the cache is full, so a session
// that wanders through many worlds cannot grow without bound.

#include <imgui.h>

#include <cstddef>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

#include "Game/Items/ItemDatabase.hpp"
#include "Game/Render/Rttex.hpp"
#include "Game/Render/SpriteAtlas.hpp"

// Forward-declared so a panel including this header does not pull in d3d11.h.
struct ID3D11Device;

namespace zephyr::ui {

/// One resident texture: the identifier ImGui draws with, plus the decoded
/// pixels for entries that had to be composited rather than loaded.
///
/// `texture` is the shader resource view as an ImTextureID. ImTextureID is a
/// 64-bit value whose zero means "invalid" (imgui.h), which a null view satisfies
/// for free -- but the view is owned by the entry, so it is released in clear()
/// and evictIfNeeded() and never by ImGui.
struct AtlasEntry {
    ImTextureID texture = ImTextureID_Invalid;
    game::AtlasImage image;
    uint64_t lastUsed = 0;
    /// True when the file was read but the pixels could not be used, so the
    /// caller can report the reason instead of silently drawing nothing.
    bool failed = false;
};

/// How an atlas name is turned into pixels.
enum class AtlasSource {
    /// A file from the game asset directory, decoded as is.
    File,
    /// A seed or tree flattened from two sprites of another atlas.
    Composite,
    /// A single sprite lifted out of another atlas, for drops and clothing.
    Sprite,
    /// A sprite reduced to one CPU colour, for Performance mode.
    Colour,
};

/// A texture plus the scale that turns pixel coordinates into UVs.
struct AtlasRef {
    ImTextureID texture = ImTextureID_Invalid;
    /// 1 / atlas width and height, so a caller can convert a sprite rectangle
    /// without knowing the atlas size.
    float invWidth = 0.0f;
    float invHeight = 0.0f;
    int width = 0;
    int height = 0;

    [[nodiscard]] bool ready() const noexcept { return texture != ImTextureID_Invalid; }
};

class AtlasTextures {
public:
    AtlasTextures() = default;
    ~AtlasTextures();

    AtlasTextures(const AtlasTextures&) = delete;
    AtlasTextures& operator=(const AtlasTextures&) = delete;

    /// The device every texture is created on. Must be set before use.
    void setDevice(ID3D11Device* device);

    /// Directory the .rttex files are read from. Must be set before use.
    void setAssetRoot(std::string root);
    [[nodiscard]] const std::string& assetRoot() const noexcept { return assetRoot_; }
    /// True once an asset root has been set and exists on disk.
    [[nodiscard]] bool assetRootUsable() const;

    enum class EntryState { Resident, Pending, Missing };

    /// Texture for an atlas, loading it on demand. `state` reports whether the
    /// entry is Resident, Pending or Missing so the caller can be honest about
    /// what it is drawing.
    AtlasRef acquire(const std::string& key, EntryState& state);

    /// Queues a tree to be flattened from `atlasKey` once that atlas is present.
    AtlasRef acquireTree(const game::ItemDefinition& seed, const game::SpriteRect& trunk,
                         const game::SpriteRect& leaves, EntryState& state);

    /// Queues a single sprite to be lifted out of an atlas.
    /// The item's own sprite, for drops and clothing.
    AtlasRef acquireSprite(const game::ItemDefinition& item, EntryState& state);
    /// The item's own sprite, looked up by id.
    AtlasRef acquireSprite(const game::ItemDatabase& items, uint32_t itemId, EntryState& state);
    /// An explicit rectangle inside the item's atlas, for connected terrain.
    AtlasRef acquireSprite(const game::ItemDefinition& item, const game::SpriteRect& rect,
                           EntryState& state);
    AtlasRef acquireSprite(const std::string& atlasKey, const game::SpriteRect& rect,
                           EntryState& state);

    /// Alpha-weighted RGB from the item's real art; no texture upload. False
    /// means unavailable or still decoding, never a colour invented for empty art.
    [[nodiscard]] bool itemColour(const game::ItemDefinition& item, const game::SpriteRect& rect,
                                  EntryState& state, game::BgraColor& colour);

    /// Decodes at most `budget` queued entries. Call once per frame.
    void pump(size_t budget = 2);

    /// Drops every texture. Must run while the device is still alive.
    void clear();

    void setCapacity(size_t entries);
    [[nodiscard]] size_t residentCount() const noexcept { return entries_.size(); }
    [[nodiscard]] size_t queuedCount() const noexcept { return queue_.size(); }
    [[nodiscard]] size_t failedCount() const;
    /// Names of the files that could not be read, for the diagnostics line.
    [[nodiscard]] std::vector<std::string> failures() const;

    /// Resolves an atlas file name to a path under the asset root. `cache` is
    /// tried first, because that is where the client puts the files it has
    /// downloaded, then the root itself.
    [[nodiscard]] std::string resolvePath(const std::string& fileName) const;

private:
    struct Request {
        std::string key;
        AtlasSource source = AtlasSource::File;
        std::string fileName;
        std::string parentKey;
        game::SpriteRect rect;
        game::SpriteRect second;
        game::BgraColor tint;
        game::BgraColor secondTint;
    };

    AtlasEntry* find(const std::string& key);
    static AtlasRef refOf(const AtlasEntry& entry);
    AtlasRef acquireComposite(const char* atlas, const game::SpriteRect& base,
                              const game::SpriteRect& overlay, const game::BgraColor& baseTint,
                              const game::BgraColor& overlayTint, EntryState& state);
    void enqueue(Request request);
    bool decode(Request& request, game::AtlasImage& out);
    void evictIfNeeded();

    std::string assetRoot_;
    /// Not owned: the device outlives this cache, and the cache is emptied before
    /// the device is released.
    ID3D11Device* device_ = nullptr;
    std::unordered_map<std::string, AtlasEntry> entries_;
    std::deque<Request> queue_;
    std::unordered_map<std::string, game::BgraColor> colours_;
    std::vector<std::string> failures_;
    uint64_t clock_ = 0;
    size_t capacity_ = 512;
};

/// Alpha-weighted average of one catalogue sprite. Public for headless tests.
[[nodiscard]] bool averageSpriteColour(const game::AtlasImage& atlas, const game::SpriteRect& rect,
                                       game::BgraColor& out);

} // namespace zephyr::ui
