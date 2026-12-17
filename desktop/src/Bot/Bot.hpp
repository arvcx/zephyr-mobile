#pragma once

// A bot instance.
//
// One Bot owns exactly one network session, one world, one local player, one
// inventory, one action queue and one automation manager. It is a plain C++
// object: the UI creates and controls it through BotManager, and Lua talks to
// it through the binding layer (never directly).

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Bot/ActionPacer.hpp"
#include "Bot/BotActions.hpp"
#include "Bot/BotConnection.hpp"
#include "Bot/Farming/FactoryPlan.hpp"
#include "Bot/Farming/PlantHarvestPlan.hpp"
#include "Bot/GeigerSignal.hpp"
#include "Bot/GhostHunt.hpp"
#include "Bot/DropProtection.hpp"
#include "Bot/BotState.hpp"
#include "Bot/Pathfinding/Pathfinder.hpp"
#include "Bot/World/BotWorld.hpp"
#include "Core/Config.hpp"
#include "Core/Error.hpp"
#include "Core/EventBus.hpp"
#include "Core/Features.hpp"
#include "Core/Logger.hpp"
#include "Core/Storage.hpp"
#include "Game/Inventory/Inventory.hpp"
#include "Game/Items/ItemDatabase.hpp"
#include "Game/Players/Player.hpp"
#include "Protocol/PacketTypes.hpp"
#include "Protocol/VariantList.hpp"

namespace zephyr::bot {

struct BotSettingsPreset;

using core::Error;
using core::ErrorCode;
using core::Result;
using core::Status;

class AutomationManager;
class AutoCollectTask;
class ChatSpamTask;
class FleetState;
class FleetModule;
using FleetHandle = std::shared_ptr<FleetState>;

struct TutorialProgress {
    std::string title;
    uint8_t count = 0;
    uint8_t goal = 0;
};

struct BotConfig {
    std::string name;
    std::string username;
    std::string password;         ///< may be empty when SecureStorage holds it
    std::string credentialKey;    ///< key used with SecureStorage
    std::string world = "FARM";
    std::string scriptName;
    std::string serverOverride;
    bool autoReconnect = true;
    /// Delay after an unexpected session loss before one automatic login retry.
    uint32_t autoReconnectDelaySeconds = 10;
    bool autoReconnectRandomDelay = false;
    struct ActivitySettings {
        uint32_t actionDelayMs = 1200, timeoutMs = 10000, maxTurns = 128;
        uint32_t maxConsecutiveFailures = 3, maxNoProgress = 4, minimumToolStock = 1;
    };
    ActivitySettings surgeryActivity, crimeActivity;
    std::string autoReconnectWorld;
    bool startPaused = false;
    /// Disconnect a live session above this measured ENet RTT; zero disables it.
    uint32_t maxPingMs = 0;
    /// Leave the world as soon as a moderator spawns in it. Off by default:
    /// leaving is visible behaviour, and a false positive (a hidden player who
    /// is not a moderator) would end a farm for nothing. Mori's
    /// `auto_leave_on_mod` is the reference.
    bool autoLeaveOnMod = false;
    /// Threshold that turns "leave the world" into "disconnect the session"
    /// when Auto Disconnect on Mod is on: the count of moderator spawns
    /// observed during this session at which the socket itself is dropped.
    /// 1 = any mod disconnects; 2+ = earlier encounters leave the world.
    /// 0 = feature off, and
    /// `autoLeaveOnMod` then means plain leave-world (the old behaviour).
    uint32_t autoDisconnectModThreshold = 0;
    uint32_t tickRateMs = 50;

    /// The connection limits the configuration file owns.
    ///
    /// `network.connect_timeout_ms`, `bots.reconnect_max_delay_ms` and
    /// `bots.pathfinding_max_nodes` are applied to every bot when it is
    /// created -- new ones and the ones read back from the profile -- so a
    /// change to the file reaches them at the next launch. They live here
    /// rather than being read from the file at use time because the bot has no
    /// access to the file: the manager owns it and hands the values over.
    uint32_t connectTimeoutMs = 10000;
    uint32_t reconnectMaxDelayMs = 60000;
    uint32_t pathfindingMaxNodes = 20000;

    /// Per-bot upstream proxy. Empty host means direct.
    ///
    /// Per bot rather than global on purpose: the point of running many bots is
    /// that each presents a different address, and a shared proxy collapses them
    /// back into one. Both the game socket and the four web login steps go
    /// through it, so "one bot, one proxy" is true of the whole session rather
    /// than of the ENet half only (PRD2 F-20, F-21a).
    std::string proxyHost;
    uint16_t proxyPort = 0;
    std::string proxyUser;
    std::string proxyPassword;
    bool proxyFromPool = false;

    /// SecureStorage key under which this bot's browser-obtained ltoken lives,
    /// when the account was signed in through the Google flow. Empty means the
    /// bot uses the username/password web handshake. The token is never stored
    /// in bots.json, for the same reason the password is not: it is a live
    /// credential, and it expires.
    std::string ltokenKey;

    /// The device identity this bot presents to the web handshake: the `rid`,
    /// `mac` and `wk` the dashboard body and the checktoken form echo.
    ///
    /// Generated once when the bot is created and reused for every session of
    /// its life, because the server compares these across calls and an account
    /// that arrives as a different machine at each login is the pattern a
    /// harvesting ban looks for. Not a credential -- it is the client's own
    /// self-description -- so it lives in bots.json beside the name.
    std::string clientRid;
    std::string clientMac;
    std::string clientWk;
    uint32_t clientProtocol = 0;
    ClientPlatform clientPlatform = ClientPlatform::Auto;

    /// Pacing applied to this bot's server actions (PRD2 F-34). Per bot so a
    /// user can slow one bot down without touching the rest of the fleet.
    ActionPacer::Settings pacing;

    /// Chat spammer: repeat a list of lines on an interval. Values only — whether
    /// it is *running* is session state, so opening the app never starts one. It
    /// is the user's own chat content, which is why it lives per bot in
    /// bots.json and never in a global config key.
    struct ChatSpamSettings {
        /// Paced by the per-bot Chat clock too (`Bot::gate(ActionKind::Chat)`),
        /// so this is an extra floor, not the only rate limit.
        uint32_t intervalMs = 3000;
        /// When enabled, add up to half the interval after each sent line.
        bool randomInterval = false;
        /// One chat line per entry. Empty lines are skipped on send.
        std::vector<std::string> messages;
    };
    ChatSpamSettings chatSpam;

    /// Which frames this bot's own wire view keeps, one gate per outer frame
    /// type a session actually carries (`netid` in Protocol/PacketTypes.hpp).
    ///
    /// A gate per type rather than one on/off because the volumes differ by
    /// orders of magnitude: an `OnSpawn` burst or a music Track is noise beside
    /// the one `GameUpdatePacket` a user is looking for. `ClientLogRequest` rides
    /// with generic text -- it is the same NUL terminated shape, and a switch for
    /// a frame the server answers at most once per session is a switch nobody
    /// flips.
    ///
    /// These are *filters*, not the capture switch: capture is armed by the
    /// panel only while the wire view is open, so a bot nobody is watching costs
    /// nothing whatever these say.
    struct PacketLogSettings {
        bool variantList = true;   ///< netid::ServerHello, and CallFunction arguments
        bool genericText = true;   ///< netid::Text, netid::ClientLogRequest
        bool gameMessage = true;   ///< netid::GameMessage
        bool updatePacket = true;  ///< netid::GameUpdatePacket
        bool trackPacket = true;   ///< netid::Track (music and sound cues)
    };
    PacketLogSettings packetLog;

    static constexpr int32_t kMaxCollectRangeTiles = 25;
    /// Auto-collect radius in tiles.
    int32_t collectRangeTiles = 5;

    /// The Automation > AutoFarm switches. Whether the farm is *running* is
    /// session state and is never stored here (the task lives in the queue);
    /// these are the values the next run reads, and the ones `AutoFarmTask`
    /// keeps in step while it runs, so a toggle takes effect without queuing
    /// anything again.
    struct AutoFarmSettings {
        bool autoCollect = false;      ///< pick up drops while farming
        bool ignoreGems = false;       ///< item 112
        bool ignoreEssences = false;   ///< items 5024/5026/5028/5030
        std::vector<uint16_t> itemBlacklist; ///< item ids deliberately left on the ground
    };
    AutoFarmSettings autoFarm;

    /// Auto-fishing. `baitItem` is a verified fishing-bait id owned in the bag
    /// (see `Game/Items/FishingItems.hpp`) and `tileX`/`tileY` the water tile
    /// it is thrown at; 0 / -1 means "not chosen", which is what keeps the task
    /// from guessing an item or a tile. `AutoFishTask` refuses a bait that is
    /// not on the verified list. Whether it is *running* is session state, the
    /// same rule as the farm and the chat spammer.
    struct AutoFishSettings {
        uint16_t baitItem = 0;
        /// Fishing rod to equip when casting. 0 means "do not auto-equip" (the
        /// user has already equipped one, or they want to pick manually). When
        /// set it must be a verified fishing rod (`fishing::isRod`) and be in
        /// the bag; it is never an unrelated hand-slot item like a Pickaxe.
        uint16_t fishingRodItem = 0;
        int32_t tileX = -1;
        int32_t tileY = -1;
        uint16_t keepItem = 0;
        std::string storageWorld;
        int32_t standX = -1;
        int32_t standY = -1;

        [[nodiscard]] bool configured() const noexcept {
            return baitItem != 0 && tileX >= 0 && tileY >= 0;
        }
    };
    AutoFishSettings autoFish;
    struct AutoGeigerSettings {
        std::string huntWorld;
        std::string pickupWorld;
        std::string lootWorld;
        std::string lootItemIds;
        int32_t rechargeMinutes = 30;
    };
    AutoGeigerSettings autoGeiger;
    struct AutoGhostSettings {
        std::string world; // Empty means the currently loaded world.
        int32_t targetCount = 0; // Zero hunts until supplies run out or the user stops.
        int32_t maxMisses = 5;
        int32_t shotIntervalMs = 250;
        int32_t idleTimeoutSeconds = 120;
        std::string pickupWorld; // Optional WORLD or WORLD|DOOR for empty jars.
        std::string storageWorld; // Optional WORLD or WORLD|DOOR for hunting rewards.
    };
    AutoGhostSettings autoGhost;

    struct MaladySettings {
        int target = 0;
        std::string world;
        std::string chat;
        int32_t x = 0;
        int32_t y = 0;
        int32_t otherX = 1;
        int32_t otherY = 0;
    };
    MaladySettings malady;

    /// Play the tutorial automatically when the server puts this session in one.
    ///
    /// A fresh account (a Google sign-in with no Growtopia account behind it) is
    /// dropped into its own tutorial world by `enter_game` alone, and the server
    /// refuses to let it join any other world until the questline is done ("You
    /// must complete the tutorial first!"). With this on, `TutorialTask` plays
    /// that questline; with it off the bot sits in the tutorial world and says
    /// so. The flag is a setting, not a task: the task exists only while the
    /// server has flagged the session.
    bool autoTutorial = false;
    bool autoAcceptLockAccess = false;
    bool autoEnterPortal = false;
    /// Whether a click that crosses a wall may break the block in the way.
    ///
    /// Off by default, and that is the safe answer: the click-to-walk path
    /// punches the block in front of the bot, and a bot that hammers a tile the
    /// server ignores (a tile it has no build rights on) looks exactly like
    /// what the anti-cheat reads as an attack. It cost the owner an account.
    /// The reference clients never dig implicitly either.
    bool digThroughBlocks = false;
    /// Place-and-break cells, as a bit mask over the 5x5 square around the bot,
    /// one bit per cell, bit index `row * 5 + col` (bit 12 = the centre = the
    /// bot's own tile). A mask rather than a single cell because a user wants
    /// to farm a *shape*, not one tile.
    /// The place-and-break cells, as a bit mask over the 5x5 square around the
    /// bot (bit `row * 5 + col`, the bot's own tile in the middle). Not a tile
    /// count: the grid is always 5x5. Zero means nothing selected.
    uint32_t placeBreakMask = 0;
    /// Which layout the mask was written in. 1 is the 5x5 grid; 0 (the
    /// default, and what every file written before 2026-11-10 carries) is the
    /// old 3x3 one, and the loader moves it over. Without this the old bit
    /// numbers would silently mean a different row of tiles: bit 0 was the
    /// tile above the bot and is now two rows above.
    uint8_t placeBreakMaskVersion = 0;
    /// The block the place-and-break task places, by item id. 0 means "not
    /// chosen", which is what keeps the task from guessing; the id must name a
    /// foreground block the bot carries, and the Automation tab picks it from
    /// the bag so a block the bot cannot place is not offered.
    uint16_t placeBreakItem = 0;
    /// The two halves of the place-and-break loop, separately switchable:
    /// Punch only = break what stands on the selected tiles and never place;
    /// Place only = fill empty selected tiles and never punch; both = the
    /// classic place-and-break. Both off is refused before a task is queued.
    bool placeBreakPunch = true;
    bool placeBreakPlace = true;
    /// Place-and-break pacing, in milliseconds between actions of each kind:
    /// `pnbPunchMs` between two punches, `pnbPlaceMs` between two placements.
    /// One per bot, edited on the PnB card, with the same value repeated. The
    /// floor over both is the Tile pacer (the server counts tile requests, and
    /// a slower loop cannot outrun it); a zero value falls back to the task's
    /// own 150 ms floor.
    uint32_t pnbPunchMs = 150;
    uint32_t pnbPlaceMs = 150;
    /// Auto-buy a world lock (9640) from a vending machine and drop it.
    ///
    /// Whether the task is *running* is session state, the same rule as the
    /// farm and the chat spammer; these are the values the `auto-buy-wl`
    /// preset reads. `autoBuyWlVendingWorld` is the world holding the vending
    /// machine (empty = not configured, the preset refuses). `autoBuyWlDrop`
    /// is the warp target where the lock is dropped, in warp format
    /// ("WORLD" or "WORLD|DOOR"; empty = drop where it was bought).
    /// `autoBuyWlGems` is the balance floor: below it the task does not even
    /// warp to the vending world, because a warp is a world load the server
    /// counts.
    bool autoBuyWl = false;
    uint64_t autoBuyWlGems = 2000;
    std::string autoBuyWlVendingWorld;
    std::string autoBuyWlDrop;

    struct CookingSettings {
        static constexpr size_t kMaxOvens = 64;
        std::string recipe;
        std::string world;
        std::vector<std::pair<int32_t, int32_t>> ovens;
        int heat = 1;
        bool seasoning = true;
        bool repeat = false;
        uint32_t maxCycles = 0;
        std::string storageWorld;
        int32_t cookX = -1;
        int32_t cookY = -1;
        std::string outputWorld;
    } cooking;

    struct AutoBuyPackSettings {
        /// The Growtopia Store packs Auto Buy Pack can buy. `storeId` is the
        /// wire id in `action|buy\nitem|<storeId>`; `price` is its gem cost;
        /// `quantity` is how many of `itemId` one purchase grants (the ×10
        /// pack's table row lists the item once — the count comes from the
        /// pack). Prices and ids: Mori's store table
        /// (`Mori/src/lua/runtime.rs`, the `packs` string:
        /// WorldLock:world_lock:2000:242,
        /// WorldLockPack:world_lock_10_pack:20000:242,
        /// SignalJammer:signal_jammer:2000:226), corroborated by gtools'
        /// item ids (WORLD_LOCK 242, SIGNAL_JAMMER 226). Not live-verified:
        /// the purchase confirmation (gem drop + exact quantity gain) is what
        /// keeps a wrong row from dropping the wrong thing, and blocks instead.
        enum class Pack { WorldLock, WorldLock10, SignalJammer };
        /// Numeric-only, so the table can stay `constexpr`: the protected
        /// build encrypts every string literal into a runtime decode call,
        /// and a literal in a constexpr initializer stops compiling there.
        /// The wire id and label are plain functions below for that reason.
        struct PackInfo {
            Pack pack;
            int price;
            uint16_t itemId;
            int quantity;
        };
        static constexpr std::array<PackInfo, 3> kPacks{{
            {Pack::WorldLock, 2000, 242, 1},
            {Pack::WorldLock10, 20000, 242, 10},
            {Pack::SignalJammer, 2000, 226, 1},
        }};

        [[nodiscard]] static const PackInfo& packInfo(Pack pack);
        [[nodiscard]] static const char* packStoreId(Pack pack);
        [[nodiscard]] static const char* packLabel(Pack pack);
        [[nodiscard]] static Pack packFromStoreId(std::string_view storeId);
        [[nodiscard]] static int packIndex(Pack pack);
        [[nodiscard]] const PackInfo& selectedPack() const { return packInfo(pack); }
        /// The cheapest balance that can ever trigger a run for this pack.
        [[nodiscard]] int minimumGems() const { return selectedPack().price; }

        bool enabled = false;
        Pack pack = Pack::WorldLock;
        /// Buy whenever the balance reaches this many gems (per bot). Must be
        /// at least the pack's price; the trigger takes the higher of the two.
        int gemsLimit = 4000;
        std::string storageWorld;

        [[nodiscard]] static bool validStorageWorld(std::string_view world);
    } autoBuyPack;

    /// Auto Wear: one wearable the bot puts on every session. On start (and on
    /// every reconnect) the bot checks the slot; if the item is already in the
    /// bag it equips it and never leaves the world, and only when it is not
    /// does it warp to `storageWorld` (WORLD or WORLD|DOOR), walk to the
    /// dropped item, pick it up and wear it.
    struct AutoWearSettings {
        bool enabled = false;
        /// The item to wear. 0 = not configured (the switch stays off in the
        /// UI until an id is set).
        uint32_t itemId = 0;
        std::string storageWorld;

        /// Same shape the other storage fields validate: letters/digits only,
        /// optional single door id after a pipe.
        [[nodiscard]] static bool validStorageWorld(std::string_view world);
    } autoWear;
    /// The 25 bits of the 5x5 grid. Not a tile count: the grid is always 5x5.
    static constexpr uint32_t kPlaceBreakMaskBits = 0x1FFFFFFu;
    /// The size of the place-and-break grid, in tiles. The bot stands in the
    /// middle, so the grid reaches two tiles in every direction.
    static constexpr int32_t kPlaceBreakGrid = 5;
    /// The bit of the bot's own tile: the middle of the grid. Nothing can be
    /// built there.
    static constexpr uint32_t kPlaceBreakCentreBit = 1u << 12;

    /// Worlds the `auto-warp-loop` preset cycles through, in order. The preset
    /// refused to take a list from the user for a while and rotated through three
    /// names compiled into it ("FARM", "BLAZE", "PENJORY"), which warps a bot into
    /// worlds nobody configured. At least two are required: a rotation of one
    /// world asks to join the world the bot is already in.
    FactoryPlan factory;
    PlantHarvestPlan plantHarvest;
    std::vector<std::string> rotationWorlds;
    std::string rotationHomeWorld;
    std::string rotationSeedStorageWorld;
    uint16_t rotationBlockId = 0;
    uint16_t rotationSeedId = 0;
    uint32_t rotationFarmSeconds = 120;
    uint32_t rotationHomeSeconds = 30;
    uint32_t rotationSeedDropAmount = 100;
    uint32_t rotationSeedStorageThreshold = 0;
    uint32_t rotationRestSeconds = 0;
    uint32_t rotationGemLimit = 0;
    bool rotationIgnorePlant = false;
    bool rotationPnbInHome = true;

    /// GrowID allowed to drive this bot by chat ("Move by Chat"). Empty = off.
    std::string chatOwner;

    [[nodiscard]] bool hasProxy() const noexcept { return !proxyHost.empty() && proxyPort != 0; }
};

/// Fills whichever of `config`'s `clientRid`/`clientMac`/`clientWk` are empty.
/// Idempotent: a bot that already has an identity keeps it, which is the point
/// -- a fresh identity per login is what makes one account look like a new
/// machine every session.
void ensureClientIdentity(BotConfig& config);

/// Per bot view used by the UI (avoids locking the Bot while drawing).
/// One server dialog, as `OnDialogRequest` sends it.
///
/// A dialog is the game's way of asking a question -- a door's passcode, a
/// lock's access grant, a vending machine's price -- and the only way to answer
/// one is `action|dialog_return` (Mori core.rs::drop_item / acceptlock /
/// acceptaccess). Nothing here answers a dialog on its own: a bot never asked
/// for one, so answering automatically would be a guess.
struct DialogRequest {
    struct Button {
        std::string id;    ///< `button|<id>|...`, usually "1"
        std::string label; ///< the button's own text, e.g. `acceptlock`
        bool legacy = false;
        bool footer = false;
    };
    /// An input the dialog is asking to be filled: `add_text_input|<callback>|
    /// <placeholder>|<default>|<maxLength>|` and its password/multiline
    /// variants, which share the same cell order.
    struct Field {
        std::string callback;    ///< the key a `dialog_return` answers with
        std::string placeholder; ///< the label the client shows
        std::string value;       ///< the default the dialog offers
        bool password = false;
        bool playerPicker = false;
        uint16_t maxLength = 0;
    };

    std::string name;  ///< `dialog_name|...`
    std::string text;  ///< the `add_text`/`add_smalltext`/`add_textbox` lines, colour codes stripped
    std::string displayText;  ///< The same lines with Growtopia colour codes.
    std::string cancelLabel;
    std::vector<Button> buttons;
    std::vector<Field> inputs;
    struct Checkbox {
        std::string callback;
        std::string label;
        bool checked = false;
    };
    std::vector<Checkbox> checkboxes;
    struct Row {
        enum class Kind { Text, Spacer, Input, Checkbox, Button };
        Kind kind;
        std::string text;
        size_t index = 0;
        uint16_t icon = 0;
        bool large = false;
    };
    std::vector<Row> rows;
    char defaultColor = 'o';
    bool quickExit = false;
    std::string title;
    /// Checkbox callbacks whose box arrives already ticked. A dialog's checkbox
    /// is `add_checkbox|<callback>|<text>|<checked>|<useLabel>|`.
    std::vector<std::string> checked;
    /// `embed_data|<key>|<value>|` pairs, in the order the server sent them.
    std::vector<std::pair<std::string, std::string>> embedded;
    /// The item `add_label_with_icon` is showing, 0 when the dialog has none.
    uint16_t iconItemId = 0;
    uint64_t sequence = 0;
};

struct BotSnapshot {
    uint32_t id = 0;
    std::string name;
    std::string username;
    BotState state = BotState::Created;
    ActivityState activity = ActivityState::Idle;
    DisconnectReason disconnectReason = DisconnectReason::None;
    std::string worldName;
    /// True when the loaded world contains an activated Signal Jammer.
    bool hiddenBySignalJammer = false;
    int32_t worldWidth = 0;
    int32_t worldHeight = 0;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t pingMs = 0;
    uint32_t maxPingMs = 0;
    std::string scriptName;
    std::string taskName;
    TaskState taskState = TaskState::Pending;
    uint64_t uptimeMs = 0;
    uint64_t packetsSent = 0;
    uint64_t packetsReceived = 0;
    std::string lastError;
    size_t playersInWorld = 0;
    size_t inventoryUsed = 0;
    uint64_t gems = 0;
    bool hasGemBalance = false;
    uint32_t level = 0;
    bool hasLevel = false;
    bool hasMalady = false;
    std::string maladyName;
    std::optional<uint64_t> maladyRemainingMs;
    /// The upstream proxy this bot uses, host:port or empty. Shown so a user can
    /// confirm at a glance that two bots really do have different addresses,
    /// which is the whole reason the setting exists.
    std::string proxy;

    /// The path this bot's *session* actually uses, read from its live
    /// ConnectionSettings rather than its configuration. Configuration and
    /// reality are set together today, but they are separate facts: this is what
    /// "proxied" means for the Switch column, and a UI that read the config
    /// would claim a proxy a bot is not actually using.
    bool socks5 = false;
    /// host:port of the proxy on the live connection, or empty when direct.
    std::string activeProxy;

    /// The last login hold, so the UI can say "banned", "2FA", "rate limited"
    /// rather than a bare "error". `loginHoldKind` is a stable token
    /// (rate_limited/two_factor/maintenance/server_overload/too_many_logins/
    /// banned/wrong_credentials/update_required/proxy/network), empty when the
    /// bot is not held. `loginHoldUntilMs` is the wall clock the hold ends at
    /// (0 when open-ended, e.g. a ban or a wrong password).
    std::string loginHoldKind;
    std::string loginHoldReason;
    uint64_t loginHoldUntilMs = 0;
};

/// One line of a bot's own log. A bot keeps a bounded copy of every message it
/// emits so the UI can show one bot's progress on its own, without the noise of
/// a fleet sharing the global console. The message text is the same string the
/// global logger receives, so the two views never disagree.
struct BotLogRecord {
    core::LogLevel level = core::LogLevel::Info;
    std::string message;
    std::chrono::system_clock::time_point time{};
    bool worldMessage = false;
};

class Bot {
public:
    Bot(uint32_t id, BotConfig config, core::EventBus* bus, const game::ItemDatabase* items);
    ~Bot();

    Bot(const Bot&) = delete;
    Bot& operator=(const Bot&) = delete;

    // -- lifecycle ----------------------------------------------------------
    using LoginPreflight = std::function<core::Status()>;
    core::Status start(std::string_view reconnectWorld = {}, const LoginPreflight& preflight = {});
    core::Status stop(DisconnectReason reason = DisconnectReason::UserRequest);
    core::Status reconnect(bool automatic = false, const LoginPreflight& preflight = {});
    [[nodiscard]] DisconnectReason disconnectReason() const noexcept { return disconnectReason_.load(); }
    /// A missing deadline means login was refused permanently.
    [[nodiscard]] std::optional<uint64_t> automaticReconnectNotBefore() const noexcept {
        if (startStopped_.load()) return std::nullopt;
        return startCooldownUntilMs_.load();
    }
    void setState(BotState state);
    void setActivity(ActivityState activity);

    [[nodiscard]] BotState state() const noexcept { return state_.load(); }
    [[nodiscard]] ActivityState activity() const noexcept { return activity_.load(); }
    [[nodiscard]] uint32_t id() const noexcept { return id_; }
    [[nodiscard]] const std::string& name() const noexcept { return name_; }
    [[nodiscard]] std::string nameSnapshot() const {
        const std::lock_guard lock(mutex_);
        return name_;
    }
    void setName(std::string value);
    [[nodiscard]] const BotConfig& config() const noexcept { return config_; }
    [[nodiscard]] BotConfig configSnapshot() const {
        const std::lock_guard lock(mutex_);
        return config_;
    }
    void updateConfig(BotConfig config);
    void clearProxyAssignment();

    // -- state accessors ----------------------------------------------------
    [[nodiscard]] BotWorld& world() { return world_; }
    [[nodiscard]] const BotWorld& world() const { return world_; }
    [[nodiscard]] bool hasWorld() const { return world_.loaded(); }

    [[nodiscard]] game::PlayerManager& players() { return players_; }
    [[nodiscard]] const game::PlayerManager& players() const { return players_; }
    [[nodiscard]] const game::Player* localPlayer() const { return players_.local(); }
    [[nodiscard]] int32_t localPlayerNetId() const { return players_.localNetId(); }

    /// Last reported coins (OnSetBux) and gems (Track or OnSetBux).
    /// Use hasBalance() to tell a reported zero gem balance from a missing balance.
    [[nodiscard]] uint64_t coins() const noexcept { return coins_.load(); }
    [[nodiscard]] uint64_t gems() const noexcept { return gems_.load(); }
    [[nodiscard]] bool hasBalance() const noexcept { return balanceKnown_.load(); }

    /// Account level / malady from OnSetBux. Zero = not reported yet.
    [[nodiscard]] uint32_t level() const noexcept { return level_.load(); }
    [[nodiscard]] bool hasLevel() const noexcept { return levelKnown_.load(); }
    [[nodiscard]] bool hasMalady() const noexcept { return malady_.load(); }

    [[nodiscard]] game::Inventory& inventory() { return inventory_; }
    [[nodiscard]] const game::Inventory& inventory() const { return inventory_; }
    /// Whether the server has sent the bag at all this session. Distinct from
    /// `inventory().usedSlots() == 0`: "the server reported an empty bag" and
    /// "the bag never arrived" are different facts, and only one is worth
    /// telling the user to wait for.
    [[nodiscard]] bool inventoryReceived() const noexcept { return serverInventoryCapacity() != 0; }
    /// Backpack capacity reported by the current session. Zero until the bag arrives.
    [[nodiscard]] uint32_t serverInventoryCapacity() const noexcept {
        return serverInventoryCapacity_.load();
    }

    [[nodiscard]] BotConnection& connection() { return connection_; }
    [[nodiscard]] const BotConnection& connection() const { return connection_; }
    /// Per-action pacing (PRD2 F-34). Shared with the automation tick so the
    /// delay it waits on and the deadline the gate enforces are one number.
    [[nodiscard]] ActionPacer& pacer() { return pacer_; }
    [[nodiscard]] const ActionPacer& pacer() const { return pacer_; }
    /// Writes the live pacer and the durable copy in one move. The detail page's
    /// slider used to feed the pacer only, so the next save() serialized the
    /// startup pacing and the edit disappeared on the next launch.
    void setPacing(const ActionPacer::Settings& settings);
    /// Auto-collect radius in tiles, clamped to 1..kMaxCollectRangeTiles on read
    /// and on write.
    [[nodiscard]] int32_t collectRangeTiles() const noexcept;
    void setCollectRangeTiles(int32_t tiles);
    /// The AutoFarm switches. A plain setter rather than `updateConfig()`,
    /// because flipping a filter must not clear a login stop or re-run
    /// `applyConfiguration()` mid-session.
    [[nodiscard]] BotConfig::AutoFarmSettings autoFarmSettings() const {
        const std::lock_guard lock(mutex_);
        return config_.autoFarm;
    }
    [[nodiscard]] bool hasBackgroundCollector() const { return autoCollectActive_.load(); }
    void setWorldSetupSupplyFilter(bool enabled) { worldSetupSupplyFilter_.store(enabled); }
    void setDirtFarmDonating(bool donating) { dirtFarmDonating_.store(donating); }
    [[nodiscard]] bool worldSetupSupplyFilter() const { return worldSetupSupplyFilter_.load(); }
    void setWorldSearchActive(bool active) { worldSearchActive_.store(active); }
    void setCollectionSwitch(bool BotConfig::AutoFarmSettings::*setting, bool enabled);
    void setAutoFarmSettings(const BotConfig::AutoFarmSettings& settings);
    void applySettingsPreset(const BotSettingsPreset& preset);
    /// Auto-fishing's bait and water tile. The same narrow setter, for the same
    /// reason: a bait change must not re-run `applyConfiguration()`.
    void setAutoFishSettings(const BotConfig::AutoFishSettings& settings);
    void setAutoGeigerSettings(const BotConfig::AutoGeigerSettings& settings);
    void setAutoGhostSettings(const BotConfig::AutoGhostSettings& settings);
    void setGhostHuntSnapshot(GhostHuntSnapshot snapshot);
    [[nodiscard]] GhostHuntSnapshot ghostHuntSnapshot() const;
    /// Whether this bot's connection retries after a socket loss. Narrow on
    /// purpose: the connection holds its own copy of the flag, so writing the
    /// config alone would not reach a live session and calling
    /// `applyConfiguration()` would also re-read the proxy and the pacer for a
    /// one-boolean change.
    void setAutoReconnect(bool enabled);
    /// Place-and-break cells in the 5x5 square around the bot, as a 25-bit mask
    /// (bit `row * 5 + col`).
    [[nodiscard]] uint32_t placeBreakMask() const noexcept;
    void setPlaceBreakMask(uint32_t mask);
    /// Whether a click may break the block in the way. Off by default: see
    /// `BotConfig::digThroughBlocks`.
    [[nodiscard]] bool digThroughBlocks() const noexcept { return config_.digThroughBlocks; }
    void setDigThroughBlocks(bool enabled);
    /// The block the place-and-break task places. Persisted beside the mask so
    /// the next Start places the same block; 0 means not chosen.
    [[nodiscard]] uint16_t placeBreakItem() const noexcept;
    [[nodiscard]] std::pair<uint32_t, uint32_t> placeBreakDelays() const;
    void setPlaceBreakDelays(uint32_t punchMs, uint32_t placeMs);
    void setPlaceBreakItem(uint16_t itemId);
    /// The chat spammer's durable values. Running it is not stored here: the task
    /// is queued by the Automation tab and cancelled with it. The interval is
    /// clamped to 500..60000 ms because a zero would fire on every tick.
    void setChatSpam(const BotConfig::ChatSpamSettings& settings);
    core::Status startChatSpam();
    void stopChatSpam();
    [[nodiscard]] std::optional<uint64_t> chatSpamSentCount() const;
    /// The world list the `auto-warp-loop` preset rotates through. Only the
    /// values are stored; whether a rotation is running is the task queue's
    /// business. Empty and blank names are dropped, because a blank name would
    /// make `warp` refuse every turn of the loop.
    void setRotationWorlds(const std::vector<std::string>& worlds);
    /// Toggle one cell on or off. The grid's click handler.
    void togglePlaceBreakCell(int32_t x, int32_t y);
    [[nodiscard]] AutomationManager* automation() { return automation_.get(); }
    [[nodiscard]] const game::ItemDatabase* items() const noexcept { return items_; }

    /// Hands this bot the shared fleet registry and publishes its own view.
    void setFleet(FleetHandle fleet);
    [[nodiscard]] const FleetHandle& fleet() const noexcept { return fleet_; }
    /// Attaches a native, fleet-aware automation module. The module runs each
    /// tick only while the fleet's AutomationConfig enables it for this bot.
    void addFleetModule(std::unique_ptr<FleetModule> module);
    /// The fleet modules attached to this bot, for the UI to list.
    [[nodiscard]] std::vector<std::string> fleetModuleNames() const;
    [[nodiscard]] core::EventBus* eventBus() const noexcept { return bus_; }

    void setEventBus(core::EventBus* bus) { bus_ = bus; }
    void setSecureStorage(core::SecureStorage* storage) { secureStorage_ = storage; }
    void setFeatures(const core::FeatureFlags* features) { features_ = features; }

    // -- per bot log --------------------------------------------------------
    /// Records one message: into this bot's bounded log and, when the global
    /// level admits it, into the shared logger. One message, two views, so the
    /// per-bot log and the console can never disagree about what happened.
    void log(core::LogLevel level, const char* fmt, ...)
#if defined(__GNUC__)
        __attribute__((format(printf, 3, 4)))
#endif
        ;
    /// A copy of the bot's log, oldest first, safe to read from the UI thread.
    [[nodiscard]] std::vector<BotLogRecord> logRecords() const;
    /// The in-game text the server sent this bot: broadcasts, chat lines, and
    /// speech bubbles. Kept apart from `log()` on purpose -- that ring is the
    /// app side (login steps, proxy, scripts), this one is what the game said.
    /// The bot detail panel shows them as two sub-tabs.
    void logGame(const std::string& message);
    [[nodiscard]] std::vector<BotLogRecord> gameLogRecords() const;
    /// Clears every ring -- app, game and wire. A Clear press means "forget what
    /// this bot showed", and splitting it per sub-tab invites a stale half after
    /// a reconnect.
    void clearLog();

    // -- wire log -----------------------------------------------------------
    /// Formats one frame from this bot's own session into the wire ring, applying
    /// the `packetLog` gates and the frame type. Called by the connection for
    /// everything it reads and everything it sends.
    void logPacket(bool outgoing, const protocol::GamePacket& packet);
    /// A copy of the wire ring, oldest first, safe to read from the UI thread.
    [[nodiscard]] std::vector<BotLogRecord> packetRecords() const;
    [[nodiscard]] uint64_t logRevision(bool packets) const noexcept {
        return (packets ? packetLogRevision_ : messageLogRevision_).load(std::memory_order_relaxed);
    }
    /// Keeps wire capture armed for `lease`. The detail page calls this on every
    /// frame its wire view is up, and letting the lease lapse is what stops
    /// capture when nobody is looking at it any more.
    void armPacketCapture(std::chrono::milliseconds lease);
    /// The wire view's frame gates. Writes the durable copy and the live atomic
    /// together, deliberately without the session reconfiguration `updateConfig`
    /// performs: flipping a filter must not touch a running connection.
    void setPacketLog(const BotConfig::PacketLogSettings& settings);

    // -- actions ------------------------------------------------------------
    /// Validates and executes an action immediately, riding the pacer. This is
    /// the only path: there is no queue.
    core::Status executeAction(const ActionRequest& request, ActionResult& result);
    core::Status moveTo(int32_t x, int32_t y);
    /// Sends a collision-resolved step from the interactive World controls.
    core::Status moveManual(float x, float y, int32_t facing, game::PlayerState state);
    [[nodiscard]] float characterGravity() const { return characterGravity_.load(); }
    [[nodiscard]] float characterJumpSpeed() const { return characterJumpSpeed_.load(); }
    core::Status walkTo(int32_t x, int32_t y, uint16_t avoidItem = 0);
    /// Mori-style walk, used by the click-to-walk map: a 4-direction A* where
    /// every step is allowed only in the direction it is taken, re-planned from
    /// the bot's actual position every step. The target is remembered and one
    /// step goes out per `tick`, so a single click walks the whole route instead
    /// of one tile: a synchronous loop cannot, because the walk pacer's own
    /// interval (500 ms) is longer than the time it needs to ask for step two.
    /// `walkTo` (the 8-direction search the automation uses, which returns its
    /// paced-out refusal to the caller) is deliberately left alone.
    core::Status walkPath(int32_t x, int32_t y);
    /// Forgets a pending walkPath target. Called by walkPath itself once it
    /// arrives, gives up, or the world changed.
    void stopWalk();
    /// True while a walkPath destination is still pending. A paced-out step does
    /// not clear it; the next tick retries.
    [[nodiscard]] bool walking() const;
    core::Status punch(int32_t x, int32_t y, bool approach = true);
    core::Status addOvenIngredient(int32_t x, int32_t y, uint16_t item);
    /// Sends the two packets a tile action needs: the TileChangeRequest and the
    /// State packet that carries PUNCH/PLACE. `fromX/Y` is the player's tile.
    core::Status sendTileAction(int32_t fromX, int32_t fromY, int32_t tileX, int32_t tileY,
                                int32_t itemId, bool punch, bool ovenIngredient = false);
    /// Sends the fishing cast or reel packet sequence without a reach check.
    /// Fishing tiles can be far from the player; the server validates reachability
    /// by the rod's range, not the bot's build range. `reel` adds the extra
    /// State packet gtools send_reel_packet appends after click_packet.
    core::Status sendFishAction(int32_t tileX, int32_t tileY, int32_t baitItemId, bool reel);
    /// The account's build and punch reach in tiles, as SetCharacterState
    /// reported it. Zero means the server has not said yet, and the reach check
    /// falls back to the client default.
    [[nodiscard]] int32_t buildRangeTiles() const noexcept { return buildRange_.load(); }
    [[nodiscard]] int32_t punchRangeTiles() const noexcept { return punchRange_.load(); }
    /// Whether a tile is inside this bot's punch reach, using the server's
    /// reported range (or the client default). Automation checks this before
    /// spending the shared tile pacer on a punch the server would refuse.
    [[nodiscard]] bool inPunchReach(int32_t tileX, int32_t tileY) const;
    /// Whether a tile is inside the client's own reach, measured from the pixel
    /// position so a player standing past the middle of its tile reaches one
    /// further on that side. Public and static for the same reason
    /// `WorldCanvas::scrolledOffset` is: no suite can open a socket, so the
    /// arithmetic is the only part that can be pinned.
    static bool tileInReach(float worldX, float worldY, int32_t fromX, int32_t fromY, int32_t tileX,
                            int32_t tileY, int32_t reach);
    core::Status place(int32_t x, int32_t y, uint16_t itemId, bool approach = true);
    core::Status drop(uint16_t itemId, uint32_t count = 0);
    core::Status dropFromInventory(uint16_t itemId, uint32_t limit);
    core::Status dropProtected(uint16_t itemId, uint32_t count);
    void cancelProtectedDrop(uint16_t itemId);
    [[nodiscard]] bool isProtectedDrop(const game::DroppedItem& drop) const;
    [[nodiscard]] bool automationOwnsCollection() const;
    /// Asks the server to resend the item data, which is what makes it send the
    /// bag on the sessions where it did not send one at login. An explicit user
    /// action (the Inventory tab's button), never part of the login flow: a
    /// live 2026-10-31 run that sent it during the login lost the world-select
    /// menu. See BotConnection::requestItemData.
    core::Status refreshItemData();
    /// Picks up one dropped item. `objectX/Y` is the item's own world pixel
    /// position and `uid` its object id, both as the server sent them. This is
    /// an ItemActivateObjectRequest: the packet points at the object, not at the
    /// player (Mori core.rs::collect).
    core::Status collectObject(float objectX, float objectY, uint32_t uid);
    core::Status wear(uint16_t itemId, size_t slot);
    /// Removes a worn item. Growtopia has no `action|unequip`; it is the same
    /// ItemActivateRequest the wear path sends, which toggles the slot
    /// (Mori core.rs::unwear).
    core::Status unwear(uint16_t itemId);
    /// Deletes items from the bag. `action|trash\n|itemID|<id>\n` (Mori
    /// core.rs::trash_item).
    core::Status trash(uint16_t itemId, uint32_t count = 0);
    /// Wrenches the tile at absolute (x, y). A wrench is a place of item 32 with
    /// the punch flag unset (Mori core.rs::wrench, wrench_at).
    core::Status wrench(int32_t x, int32_t y, bool approach = true);
    /// Wrenches a player by net id: `action|wrench\n|netid|<id>\n`.
    core::Status wrenchPlayer(uint32_t netId);
    /// Respawns the local player: `action|respawn\n` (Mori core.rs::respawn).
    core::Status respawn();
    /// Buy a store item by its pack id: `action|buy\nitem|<item>\n`
    /// (Mori core.rs::buy).
    core::Status buy(std::string_view item);
    /// The body of an `action|dialog_return`, exposed so the wire form can be
    /// pinned by a test with no socket. `fields` is the caller's own
    /// `key|value` lines: every dialog in the game varies in exactly those.
    static std::string dialogReturnText(std::string_view name, std::string_view fields);
    /// Answers the dialog on screen:
    /// `action|dialog_return\ndialog_name|<name>\n<fields>`.
    ///
    /// The dialog name and the field lines are the whole contract (Mori
    /// core.rs: `dialog_name|drop_item` + `itemID|<id>|<count>|`, or
    /// `dialog_name|popup` + `netID|<id>` + `buttonClicked|acceptlock`). A name
    /// carrying a newline would arrive as a second action line and hand a script
    /// arbitrary verbs, so it is refused rather than trimmed.
    core::Status dialogReturn(std::string_view name, std::string_view fields = {});
    core::Status replyToWrenchDialog(uint64_t sequence, std::string_view fields,
                                    ActionKind pacing = ActionKind::Tile);
    /// The `itemID|...|` + `count|...|` lines a drop/trash confirmation answers
    /// with, exposed so the wire form is pinned by a test with no socket.
    ///
    /// Dropping is two steps, not one: `action|drop` only opens the server's
    /// `drop_item` dialog, and nothing leaves the bag until it is answered
    /// (Mori core.rs::drop_item arms a dialog callback for exactly this; gtools
    /// auto_empty sends the same two frames). Sending only the first frame is
    /// the whole reason `Bot::drop` looked like it worked and dropped nothing.
    static std::string itemDialogFields(uint16_t itemId, uint32_t count);
    /// The last OnDialogRequest the server sent, copied under its own lock: the
    /// network thread writes it and the UI or a script reads it.
    [[nodiscard]] DialogRequest lastDialog() const;
    struct ServerActivity {
        uint64_t sequence = 0;
        std::vector<std::pair<uint64_t, std::string>> messages;
        bool gap = false;
    };
    /// Bounded raw server console messages; excludes parsed chat and broadcasts.
    [[nodiscard]] ServerActivity serverActivitySince(uint64_t sequence) const;
    struct WrenchDenial {
        uint64_t sequence = 0;
        std::string text;
    };
    [[nodiscard]] WrenchDenial lastWrenchDenial() const;
    [[nodiscard]] std::string activeMalady() const;

    /// The last `SendParticleEffect` the server sent, expressed in tiles.
    ///
    /// A fishing bite has no packet of its own -- `GONE_FISHIN` (0x1F) is a chat
    /// line, not an implementation -- and the only thing the server animates when
    /// a fish takes the hook is a particle at the bobber's own pixel position.
    /// gtools reads it exactly this way (`extension/auto_fish.py`: vector_x/32,
    /// vector_y/32), and it is the same `vector_x`/`vector_y` pair a `State`
    /// packet carries, so this needs no new decode.
    struct ParticleHit {
        int32_t x = -1;   ///< tile, -1 when no particle has arrived
        int32_t y = -1;
        uint64_t atMs = 0; ///< monotonic arrival time, so a stale hit is tellable
    };
    [[nodiscard]] ParticleHit lastParticle() const;
    [[nodiscard]] std::optional<GeigerSignal> lastGeigerSignal() const;
    [[nodiscard]] uint64_t worldGeneration() const noexcept { return portalWorldGeneration_.load(); }

    /// The GrowID the server reported for this session (`SetHasGrowID`). Empty
    /// until it does; an ltoken login knows the account name from nowhere else.
    [[nodiscard]] std::string growId() const;

    // -- tutorial -----------------------------------------------------------
    /// A stage that sees no server confirmation for five minutes ends that
    /// attempt. Requeue no sooner than this, so a permanently unreachable target
    /// cannot turn into a packet storm on every tick.
    static constexpr uint64_t kTutorialRetryDelayMs = 30000;
    /// Whether a server tutorial signal or a confirmed fallback world began the tutorial.
    [[nodiscard]] bool isFtueSession() const noexcept { return ftueActive_.load(); }
    /// Drains the tutorial-completion titles the server has sent since the last
    /// call. Each title is the exact task name from the "completed the task: X"
    /// console line, colour codes stripped.
    [[nodiscard]] std::vector<std::string> consumeTutorialCompletions();
    [[nodiscard]] std::optional<TutorialProgress> consumeTutorialProgress();
    /// Returns true once and resets: the server pushed the Seed Diary RML UI.
    [[nodiscard]] bool consumeSeedDiaryShown();
    [[nodiscard]] bool consumeTutorialWelcomePopup();
    /// Sends a one-shot tutorial verb (e.g. `action|complete_seeddiary_tutorial`)
    /// through the Tile pacer gate, as GENERIC_TEXT.
    core::Status sendTutorialVerb(std::string_view verb);
    /// Called by TutorialTask when a stage times out. Releases the once-per-login
    /// latch after a cooldown so the task can resume from its checkpoint instead
    /// of leaving the switch on with no task behind it.
    void noteTutorialStalled(uint64_t nowMs);
    /// Activates a tile (door, switch, …): a TileActivateRequest carrying the
    /// player's pixel position and the target tile (Mori core.rs::active_tile).
    core::Status activateTile(int32_t x, int32_t y);
    /// Sends a State packet that only flips the facing direction
    /// (Mori core.rs::set_direction). No movement.
    core::Status setDirection(bool facingLeft);

    struct ChatMoveCommand {
        enum class Kind { None, Move, Claim, IndexedMove };
        Kind kind = Kind::None;
        int32_t index = -1;
        int32_t x = 0;
        int32_t y = 0;
    };
    static ChatMoveCommand parseChatMoveCommand(std::string_view message);
    static bool chatMoveOwnerMatches(std::string_view speaker, std::string_view owner);

    core::Status say(std::string_view message);
    core::Status joinWorld(std::string_view worldName);
    core::Status leaveWorld();

    /// Warps to another world: the user-facing form of joinWorld.
    ///
    /// joinWorld is the wire primitive and is what the login flow calls, because
    /// a join there is not an action the server rate limits the same way — the
    /// login gate is already pacing that. warp is what a running bot calls, and
    /// it differs in four ways that all matter:
    ///
    ///  * it refuses unless the bot is actually online. A warp sent from a
    ///    disconnected bot would "succeed" at the socket level and then sit
    ///    there, which reads as a hang rather than a refusal;
    ///  * it refuses a warp to the world the bot is already in, because the
    ///    server would answer with a full world load for nothing;
    ///  * it goes through the Warp pacer clock, so a rotation loop cannot ask
    ///    for a new world twice a second;
    ///  * it cancels running automation, because every task caches tile lists
    ///    and player positions that belong to the world being left.
    ///
    /// `remember` writes the new world into the bot's configuration, so a
    /// reconnect comes back here rather than in the world it started in. A
    /// rotation passes false: it owns the list and must not have its rotation
    /// index rewritten under it.
    ///
    /// A paced-out warp returns BOT_ACTION_RATE_LIMITED carrying
    /// retry_after_ms and sends nothing — see pacedOut(), which is how a caller
    /// tells that apart from a real failure.
    core::Status warp(std::string_view worldName, bool remember = true);
    /// Rotation tasks use the same guarded, paced warp without cancelling the
    /// automation queue that is currently executing the task.
    core::Status warpForAutomation(std::string_view worldName);
    void stopRetryingAutomationWarp(std::string_view worldName);

    /// Everything warp would refuse, and nothing else. Sends no packets, takes
    /// no pacing slot and cancels nothing, so it is safe to call from a draw
    /// path to decide whether the button should be enabled and what its tooltip
    /// should say (PRD G-9).
    ///
    /// This exists because the alternative — calling warp() and seeing whether
    /// it worked — is a UI that warps the bot while merely looking at it.
    [[nodiscard]] core::Status canWarp(std::string_view worldName) const;
    /// World names offered in the UI: the ones this bot has visited, its
    /// configured world, and a few common ones. Never invented from server data.
    [[nodiscard]] std::vector<std::string> warpSuggestions() const;
    struct WorldMenu {
        std::vector<std::string> top;
        std::vector<std::string> owned;
        std::vector<std::string> recent;
    };
    [[nodiscard]] WorldMenu worldMenu() const;

    // -- world helpers ------------------------------------------------------
    /// Parses a world blob and moves the bot into the in world state.
    core::Status loadWorldData(std::span<const uint8_t> data);
    void handleTileUpdate(int32_t x, int32_t y, const game::Tile& tile);

    /// Feeds a server packet into the bot as if the connection had received it.
    /// Public so a test (or a replay) can drive the state machine without a
    /// server. It takes a real GameUpdatePacket rather than a name plus a
    /// variant list, because that combined shape is something the game does not
    /// send: a CallFunction is one packet with its own header.
    void dispatchPacket(const protocol::GameUpdatePacket& update);
    void dispatchTrack(std::string_view text);
    /// Answers the server's logon acceptance with `action|enter_game` and moves
    /// to EnteringWorld. Public because it is the whole content of one
    /// CallFunction and a test needs to reach it without a socket.
    void acceptLogon();
    /// Same, for the binary game update packets the connection decodes.
    void dispatchGameUpdate(const protocol::GameUpdatePacket& update);

    /// One `netid::Text` / `netid::GameMessage` frame from a live session, as
    /// the connection received it. The frames that change anything are the ones
    /// that end the session (`action|logon_fail` preceded by its `action|log`
    /// message) and `action|request_token`; everything else here is chatter that
    /// the connection has already logged. Runs on the reactor thread, so it only
    /// records what to do and `tick` applies it. Public because a test drives it
    /// without a socket.
    void handleServerText(const std::string& text);

    /// Called from the manager on a fixed cadence. Never blocks.
    void tick(uint64_t nowMs);

    [[nodiscard]] BotSnapshot snapshot() const;
    [[nodiscard]] uint64_t uptimeMs() const;
    /// How many login attempts this bot has made in the last hour. The server
    /// counts logins per account and soft-blocks an account that retries too
    /// often, so this is the budget a Start press is about to spend. Nothing
    /// kept it before, which left a user retrying a refused login with no way to
    /// see the drain.
    [[nodiscard]] uint32_t loginsLastHour() const;

private:
    core::Status resolveCredentials(BotCredentials& out) const;
    /// Records the UI hold shown while a login is refused (banned, 2FA, rate
    /// limited, …). Held under its own mutex because the login thread writes it
    /// and the UI reads it.
    void setLoginHold(std::string kind, std::string reason, uint64_t untilWallMs);
    void clearLoginHold();
    /// Appends one timestamp per login attempt. Called from start(), i.e. from
    /// whichever thread runs the login; loginsLastHour() prunes and reads it
    /// from the UI thread.
    void recordLoginAttempt();
    /// Recomputes the atomic the network thread reads from the gate struct.
    void applyPacketGates(const BotConfig::PacketLogSettings& settings);
    /// The one pacing gate every rate-limited verb calls before sending
    /// anything. Returns BOT_ACTION_RATE_LIMITED with `retry_after_ms` when the
    /// action is too early, having sent nothing.
    core::Status gate(ActionKind kind);
    void applyTileUpdatePayload(const protocol::GameUpdatePacket& update);
    void applyTileChangeEcho(const protocol::GameUpdatePacket& update);
    void applyTileUpdatesMultiple(const protocol::GameUpdatePacket& update);
    void applyItemChangeObject(const protocol::GameUpdatePacket& update);
    void applyNpcPacket(const protocol::GameUpdatePacket& update);
    void applyCallFunction(const protocol::GameUpdatePacket& update);
    /// Advances a walkPath target by at most one step. Runs on the tick thread
    /// and once from walkPath itself, so the first step is not a tick late.
    core::Status pumpWalk();
    /// Parses an OnDialogRequest pipe map into `lastDialog_` and publishes it.
    void recordDialog(const protocol::PipeMap& payload);
    void recordWrenchDenial(const std::string& text);
    void applyLockAccessAnswer();
    void noteLockAccessOffer(std::string_view text);
    void applyAutoPortal();
    /// Remembers which drop/trash dialog to answer, before the request goes out.
    core::Status requestItemDialog(bool trash, uint16_t itemId, uint32_t count, bool protectedDrop = false,
                                 bool ownDrop = false);
    void clearItemDialogs();
    /// Sends the answer `recordDialog` built for that request. Runs on the tick
    /// thread, because answering from the reactor would put a paced send on a
    /// thread that owns no pacer state.
    void applyItemDialogAnswer(bool allowDismiss);
    struct PendingChatMove {
        ChatMoveCommand command;
        std::string speaker;
    };
    void applyChatMoveCommand();
    /// Applies a refusal `handleServerText` recorded, and honours a pending
    /// `action|request_token`. Runs on the tick thread because both end the
    /// session, and the reactor thread must not join itself.
    void applyServerRefusals(uint64_t now);
    void answerPingRequest(const protocol::GameUpdatePacket& update);
    bool updateLocalPosition(float x, float y);
    void onLocalTileCorrected(int32_t x, int32_t y);
    /// Decodes the `avatar` pipe map of an OnSpawn into clothing slots.
    void parseAvatar(const std::string& avatar, game::Player& player) const;
    /// Applies NotifyInventory / ItemUpdate / InventoryItemUpdate.
    /// Decodes a SendInventoryState blob: u8 pad, u32 size, u16 count, then
    /// (u16 id, u8 amount, u8 flag) per item. Not a variant list.
    void applyInventoryState(std::span<const uint8_t> data);
    /// A single inventory change (ModifyItemInventory). Distinct from the full
    /// state because it is a normal packet field layout, not a blob.
    void applyModifyItemInventory(const protocol::GameUpdatePacket& update);
    /// Adds `amount` of an item to the bag model, stacking onto an existing slot
    /// and clamping at the game's 200-per-item limit. Shared by the pickup path
    /// (ItemChangeObject) and ModifyItemInventory, because both learn about an
    /// add and neither may invent a slot.
    void addInventoryItem(uint16_t itemId, uint32_t amount);
    void applyConfiguration();
    core::Status warpImpl(std::string_view worldName, bool remember, bool cancelAutomation);
    void publishState(BotState from, BotState to);

    uint32_t id_ = 0;
    BotConfig config_;
    std::string name_;
    core::EventBus* bus_ = nullptr;
    const game::ItemDatabase* items_ = nullptr;
    core::SecureStorage* secureStorage_ = nullptr;
    const core::FeatureFlags* features_ = nullptr;

    /// The bounded per-bot log. Declared before connection_ on purpose: members
    /// are destroyed in reverse, and the connection's teardown must not be able
    /// to append to a log that has already been destroyed. Guarded by its own
    /// mutex, not mutex_, because the network thread, the tick thread and the UI
    /// all read and write it and a log line must never be blocked behind a world
    /// parse.
    static constexpr size_t kMaxLogRecords = 2000;
    mutable std::mutex logMutex_;
    std::atomic<uint64_t> messageLogRevision_{0};
    std::atomic<uint64_t> packetLogRevision_{0};
    std::deque<BotLogRecord> logRecords_;
    /// In-game text (broadcasts, chat, bubbles), same policy and same mutex as
    /// logRecords_: written from the network thread, read from the UI.
    std::deque<BotLogRecord> gameLogRecords_;
    /// The wire: every frame read or sent while capture is armed. Its own ring
    /// and the same mutex, but it never reaches the shared logger -- a wire log
    /// in the global console would bury every real message under packet dumps.
    std::deque<BotLogRecord> packetLogRecords_;

    /// One bit per `BotConfig::PacketLogSettings` gate. Read on the network
    /// thread for every frame, so it is an atomic that `applyConfiguration`
    /// writes rather than a read of `config_`, which the UI thread rewrites.
    std::atomic<uint32_t> packetGates_{0};
    static constexpr uint32_t kGateVariantList = 1u << 0;
    static constexpr uint32_t kGateGenericText = 1u << 1;
    static constexpr uint32_t kGateGameMessage = 1u << 2;
    static constexpr uint32_t kGateUpdatePacket = 1u << 3;
    static constexpr uint32_t kGateTrackPacket = 1u << 4;

    /// Account balances reported by the server.
    std::atomic<uint64_t> coins_{0};
    std::atomic<uint64_t> gems_{0};
    /// Distinguishes a real zero balance from one the server has not sent yet.
    std::atomic<bool> balanceKnown_{false};
    std::atomic<uint32_t> level_{0};
    std::atomic<bool> levelKnown_{false};
    std::atomic<bool> malady_{false};
    std::atomic<BotState> state_{BotState::Created};
    std::atomic<ActivityState> activity_{ActivityState::Idle};
    std::atomic<DisconnectReason> disconnectReason_{DisconnectReason::None};
    std::atomic<uint32_t> maxPingMs_{0};
    std::string lastError_;
    /// The last dialog the server sent. Written from the network thread by
    /// recordDialog, read by lastDialog() on the UI or a script thread, so it
    /// has its own mutex rather than riding mutex_ behind a world parse.
    mutable std::mutex dialogMutex_;
    DialogRequest lastDialog_;
    uint64_t serverActivitySequence_ = 0;
    std::deque<std::pair<uint64_t, std::string>> serverActivity_;
    WrenchDenial lastWrenchDenial_;
    std::string pendingLockAccessFields_;
    uint64_t pendingLockAccessUntil_ = 0;
    bool lockAccessProbed_ = false;
    std::atomic<bool> lockAccessNotice_{false};
    std::atomic<uint64_t> portalWorldGeneration_{0};
    uint64_t autoPortalGeneration_ = 0;
    int32_t autoPortalX_ = -1;
    int32_t autoPortalY_ = -1;
    uint16_t autoPortalItem_ = 0;
    void updateMaladyFromConsole(std::string_view message);
    void clearMalady();

    mutable std::mutex maladyMutex_;
    const char* activeMalady_ = nullptr;
    uint64_t maladyEndsAtMs_ = 0;
    /// The GrowID the server reported. Written from the network thread by the
    /// SetHasGrowID handler, read by the UI through snapshot(), so it has its own
    /// mutex for the same reason the dialog does.
    mutable std::mutex identityMutex_;
    std::string growId_;
    /// One in-flight Drop or Trash request, shared by the caller, reactor and tick.
    struct ItemDialogRequest {
        std::string_view name;
        uint16_t itemId = 0;
        uint32_t count = 0;
        uint64_t expiresAt = 0;
        uint64_t sequence = 0;
        bool ready = false;
        bool protectedDrop = false;
        bool ownDrop = false;
    };
    std::mutex itemDialogMutex_;
    ItemDialogRequest pendingItemDialog_;
    mutable DropProtection ownDrops_;
    uint64_t itemDialogSequence_ = 0;
    std::string pendingDismissAnswer_;
    mutable std::mutex chatMoveMutex_;
    std::optional<PendingChatMove> pendingChatMove_;
    /// The last particle effect, written by the reactor thread on
    /// `SendParticleEffect` and read by the tick thread when a fishing task is
    /// running, so it needs the same lock treatment the dialog has.
    mutable std::mutex particleMutex_;
    ParticleHit lastParticle_;
    std::optional<GeigerSignal> lastGeigerSignal_;
    GhostHuntSnapshot ghostHunt_;
    /// Build and punch reach in tiles, written by the SetCharacterState handler
    /// on the network thread, read by the reach check on the tick thread. Zero
    /// until the server reports one.
    std::atomic<int32_t> buildRange_{0};
    std::atomic<int32_t> punchRange_{0};
    /// Values from SetCharacterState, echoed only in an in-world ping reply.
    std::atomic<int32_t> characterState_{0};
    std::atomic<float> characterVelocity_{0.0f};
    std::atomic<float> characterGravity_{0.0f};
    std::atomic<float> characterJumpSpeed_{0.0f};
    /// Tutorial state, driven by CallFunction handlers on the reactor thread and
    /// consumed by TutorialTask on the tick thread.
    std::atomic<bool> ftueActive_{false};
    /// The server refused a world join with "must complete the tutorial
    /// first": this is the signal that the account is in a tutorial state the
    /// FTUE flag alone did not describe (the flag never arrived on the
    /// seller-token session below). Set on the reactor thread, read by tick.
    std::atomic<bool> tutorialRefused_{false};
    /// Once per session: the auto-tutorial warped the bot to its own world.
    /// Latched only on a sent warp (a paced refusal retries next tick), so a
    /// session cannot drift into a warp loop against a world that just refused.
    std::atomic<bool> tutorialWarped_{false};
    std::atomic<bool> tutorialQueued_{false};
    std::atomic<uint64_t> tutorialNextRetryAtMs_{0};
    mutable std::mutex tutorialMutex_;
    std::vector<std::string> tutorialCompletions_;
    std::optional<TutorialProgress> tutorialProgress_;
    bool seedDiaryShown_ = false;
    bool tutorialWelcomePopup_ = false;
    std::atomic<uint64_t> startedAtMs_{0};
    /// Wall-clock time of each login attempt still inside the one-hour window,
    /// oldest first. Mutable because the accessor is what prunes it: a bot that
    /// has not logged in for an hour must stop counting without needing another
    /// attempt to trigger a prune.
    mutable std::mutex loginTimesMutex_;
    mutable std::deque<uint64_t> loginTimesMs_;
    /// Set once acceptLogon has answered the server during connect(), so the
    /// post-connect join in start() does not send a duplicate. A redirected
    /// session answers the logon on the second host inside connect(), and the
    /// duplicate join it used to send was answered with a world load that was
    /// then discarded.
    std::atomic<bool> logonHandled_{false};
    /// One login attempt at a time per bot. A Stop makes the attempt return as
    /// soon as it reaches its next checkpoint, but a worker inside a web step
    /// (an HTTP timeout is 20 s) can outlive the Stop; a second Start in that
    /// window used to clear the stop flag the old attempt was polling, so BOTH
    /// logins went out and the server answered the second with "ALREADY ON?!",
    /// kicking the first while it shared this bot's single socket (live log
    /// 2026-10-30 22:14). start() refuses while this is set and clears it on
    /// every exit path.
    std::atomic<bool> loginInFlight_{false};
    /// How many times the world join has been re-sent while waiting for the map
    /// data. Reset whenever the bot enters a world or starts a fresh session.
    std::atomic<uint32_t> worldRetryCount_{0};
    std::atomic<bool> waitingForRedirectedMap_{false};
    std::atomic<bool> worldHandshakeFailed_{false};
    /// OnSpawn runs on the connection reactor; tick owns disconnect because
    /// stopping the connection from its own callback would join that thread.
    std::atomic<uint32_t> modSpawnsThisSession_{0};
    std::atomic<bool> pendingModDisconnect_{false};
    /// The world the user asked for, and the only world a session will join on
    /// its own. Nothing else answers the world-select menu: a client that logs
    /// in and immediately requests a world is behaving unlike a player, and an
    /// account that has not finished the tutorial is kicked for it ("You must
    /// complete the tutorial first!"). Set by warp(), cleared when the world
    /// loads, when the join fails, and on a fresh start.
    mutable std::mutex warpMutex_;
    std::string pendingWarpWorld_;
    WorldMenu worldMenu_;  ///< Guarded by warpMutex_.
    std::vector<std::string> recentWorlds_;  ///< Successfully loaded worlds, newest first.
    bool redirectedJoinRetried_ = false;  ///< Guarded by warpMutex_, once per warp.
    /// Login-attempt backoff. A failed login sets `startCooldownUntilMs_`; start()
    /// refuses inside the window. The window grows with `startFailures_` and is
    /// cleared by a successful login, so a soft-limit cannot be hammered away.
    static constexpr uint64_t kStartCooldownBaseMs = 5000;
    static constexpr uint64_t kStartCooldownMaxMs = 120000;
    std::atomic<uint32_t> startFailures_{0};
    std::atomic<uint64_t> startCooldownUntilMs_{0};
    /// Set when the server refused the login permanently (wrong password, or an
    /// update required). start() refuses until the user explicitly clears it by
    /// reconfiguring the bot, because retrying either locks the account or does
    /// nothing at all.
    std::atomic<bool> startStopped_{false};
    /// The hold shown in the UI: a stable kind token, a reason, and the wall
    /// clock it ends at. Written on every failed start, cleared on success.
    mutable std::mutex holdMutex_;
    std::string loginHoldKind_;
    std::string loginHoldReason_;
    uint64_t loginHoldUntilMs_ = 0;
    /// The server's own text channel on a live session, written by
    /// `handleServerText` on the reactor thread and drained by `tick`.
    mutable std::mutex serverTextMutex_;
    std::optional<game::LoginCooldown> pendingRefusal_;
    /// The last `action|log` body that looked like a refusal. The server sends
    /// the phrase ("too many people logging in", the ban text with its duration)
    /// in that frame and `action|logon_fail` in the next one, so the second frame
    /// alone has nothing to classify.
    std::string lastServerLog_;
    /// `action|request_token` asks for a fresh ltoken. Honoured on the tick
    /// thread, once per session: a second one honoured immediately is a
    /// reconnect loop, which is the traffic pattern that gets an account held.
    std::atomic<bool> tokenRefreshRequested_{false};
    std::atomic<bool> tokenRefreshUsed_{false};
    /// Timestamp when the bot entered the current state. Used to timeout
    /// EnteringWorld if the server never sends the world data.
    std::atomic<uint64_t> stateEnteredAtMs_{0};
    /// Bumped when the server repositions the bot (`OnSetPos`). Walk loops
    /// capture it and abort when it changes: a precomputed path belongs to the
    /// position it was built for, and after a server move the bot is somewhere
    /// else entirely (Mori's `pathfind_recalc`).
    std::atomic<uint64_t> positionEpoch_{0};
    /// A click-to-walk target, advanced one step per tick by pumpWalk. The
    /// world name is stored with it: every path that drops a world goes through
    /// BotWorld::reset, and comparing names is what stops a target from outliving
    /// the world it was clicked in without touching any of those call sites.
    mutable std::mutex walkMutex_;
    bool walkActive_ = false;
    int32_t walkTargetX_ = 0;
    int32_t walkTargetY_ = 0;
    std::string walkWorld_;
    /// The block the walk is digging at, and how many punches have gone at it.
    /// A punch only reaches the wire, so the tile staying solid is the only
    /// signal that it is not going to break (someone else's world, a permission
    /// tile). Without the cap this would punch every 150 ms forever, which is
    /// the packet pattern the pacer exists to avoid.
    int32_t walkDigX_ = -1;
    int32_t walkDigY_ = -1;
    int32_t walkDigTries_ = 0;
    /// The number of punches this block is allowed, captured from its health the
    /// first time it is targeted. Recomputed health would shrink with every hit.
    int32_t walkDigBudget_ = 0;

    BotConnection connection_;
    BotWorld world_;
    mutable std::mutex jammerCacheMutex_;
    mutable uint64_t jammerCacheRevision_ = UINT64_MAX;
    mutable bool jammerCacheActive_ = false;
    game::PlayerManager players_;
    game::Inventory inventory_;
    /// Set by the first SendInventoryState of a session, cleared on stop. The
    /// packet is sent once per login, so this is "did the server tell us".
    std::atomic<uint32_t> serverInventoryCapacity_{0};
    std::atomic<bool> factoryResumePending_{false};
    /// True while the AutoCollect switch (not the Collect button) started the
    /// "auto-collect" task, so the tick hook cancels exactly the task it owns.
    std::atomic<bool> autoCollectActive_{false};
    std::atomic<bool> worldSetupSupplyFilter_{false};
    std::atomic<bool> dirtFarmDonating_{false};
    std::atomic<bool> worldSearchActive_{false};
    uint64_t autoCollectWorld_ = 0;
    std::unique_ptr<AutoCollectTask> autoCollector_;
    bool tickOwnerFollow(uint64_t now);
    void tickAutoCollect(uint64_t now);
    bool tickAutoBuyPack(uint64_t now);
    bool tickAutoWear(uint64_t now);

    struct AutoBuyPackRun {
        enum class Phase { Idle, Buy, ConfirmBuy, Storage, ConfirmDrop, Return };
        Phase phase = Phase::Idle;
        uint64_t deadline = 0;
        uint64_t nextStart = 0;
        uint64_t gemsBeforeBuy = 0;
        /// Snapshot of the chosen pack at run start, so editing the settings
        /// mid-trip cannot change what the confirmation and the drop expect.
        std::string storeId;
        uint16_t itemId = 242;
        int price = 2000;
        uint32_t quantity = 1;
        uint32_t originalCount = 0;
        uint32_t countBeforeAction = 0;
        bool warpSent = false;
        bool blocked = false;
        std::string origin;
        std::string storage;
    } autoBuyPackRun_;

    /// The Auto Wear state machine. Independent of the automation queue: a
    /// user who enables Auto Wear does not want the farm paused for it, so it
    /// only claims the tick when it has somewhere to be (a storage trip).
    struct AutoWearRun {
        enum class Phase { Idle, Wear, ToStorage, Collect, Return };
        Phase phase = Phase::Idle;
        uint64_t deadline = 0;
        bool warpSent = false;
        bool blocked = false;
        std::string origin;
        std::string storage;
        /// The settings the last decision was made under: editing the item or
        /// the world clears `blocked` so a corrected setting is tried.
        uint32_t lastItem = 0;
        std::string lastStorage;
    } autoWearRun_;
    core::Status stopSession(DisconnectReason reason, bool keepAutomation);
    bool suspendAutomationForReconnect();
    ActionPacer pacer_;
    mutable std::mutex chatSpamMutex_;
    std::unique_ptr<ChatSpamTask> chatSpam_;
    std::unique_ptr<AutomationManager> automation_;

    /// The shared fleet registry, so this bot can see and be seen by the others.
    /// Null when the bot runs standalone (a test), in which case fleet modules
    /// are simply not run.
    FleetHandle fleet_;
    /// Native, fleet-aware automation modules. Each is gated per tick by the
    /// AutomationConfig the FleetState carries, so it can be toggled live.
    std::vector<std::unique_ptr<FleetModule>> fleetModules_;

    mutable std::mutex mutex_;
};

using BotPtr = std::shared_ptr<Bot>;

} // namespace zephyr::bot
