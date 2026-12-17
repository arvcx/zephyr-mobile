// Core layer: JSON, config, storage layout, event bus, tasks, logging.

#include "Bot/LoginGate.hpp"
#include "Core/Config.hpp"
#include "Core/CrashHandler.hpp"
#include "Core/DiscordPresence.hpp"
#include "Core/Encoding.hpp"
#include "Core/Error.hpp"
#include "Core/EventBus.hpp"
#include "Core/Json.hpp"
#include "Core/LicenseEndpoint.hpp"
#include "Core/Logger.hpp"
#include "Core/Storage.hpp"
#include "Core/TaskManager.hpp"
#include "Core/Features.hpp"
#include "Core/Update.hpp"
#include "Network/HttpClient.hpp"
#include "Network/TcpSocket.hpp"
#include "Protocol/Crypto.hpp"
#include "TestHarness.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#else
#include <process.h>
// The crash child test creates a process with CreateProcessA and reads its exit
// code; those declarations live here. NOMINMAX keeps windows.h's min/max macros
// out of std::min/std::max in this file.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define getpid _getpid
#endif

using namespace zephyr::core;
using namespace zephyr::bot;
using zephyr::game::LoginFailure;

namespace {

/// The harness main() does not expose argv, and the crash test needs to
/// re-execute this binary, so main() at the bottom of this file stashes it here.
const char* g_argv0 = nullptr;

/// Unique scratch directory per test so ctest can run in parallel.
class TempDir {
public:
    explicit TempDir(const std::string& name) {
        path_ = std::filesystem::temp_directory_path() /
                ("zephyr-test-" + name + '-' + std::to_string(::getpid()));
        std::filesystem::remove_all(path_);
        std::filesystem::create_directories(path_);
    }

    ~TempDir() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }

    [[nodiscard]] std::string path() const { return path_.string(); }

private:
    std::filesystem::path path_;
};

} // namespace

LUM_TEST(DiscordPresence, publishesTwoButtonsWithAssetsAndElapsedTime) {
    PresenceActivity activity;
    activity.details = "Managing 2 bots";
    activity.largeImageKey = "zephyr";
    activity.buttons = {{{"Zephyr Discord", "https://discord.gg/example"},
                         {"Zephyr Website", "https://example.com/hub"}}};
    activity.partyCurrent = 2;
    activity.partyMax = 4;

    const auto parsed = JsonValue::parse(discord::buildActivityPayload(&activity, 42, 1700000000));
    LUM_CHECK(parsed.hasValue());
    if (!parsed.hasValue()) return;
    const auto& args = parsed.value()["args"];
    const auto& presence = args["activity"];
    LUM_CHECK_EQ(args.getInt("pid", 0), 42);
    LUM_CHECK_EQ(presence.getInt("type", -1), 0);
    LUM_CHECK_EQ(presence["timestamps"].getInt("start", 0), 1700000000);
    LUM_CHECK_EQ(presence["assets"].getString("large_image", ""), std::string("zephyr"));
    const auto& partySize = presence["party"]["size"].asArray();
    LUM_CHECK_EQ(partySize.size(), size_t{2});
    if (partySize.size() == 2) {
        LUM_CHECK_EQ(partySize[0].asInt(), 2);
        LUM_CHECK_EQ(partySize[1].asInt(), 4);
    }
    const auto& buttons = presence["buttons"].asArray();
    LUM_CHECK_EQ(buttons.size(), size_t{2});
    if (buttons.size() == 2) {
        LUM_CHECK_EQ(buttons[0].getString("label", ""), std::string("Zephyr Discord"));
        LUM_CHECK_EQ(buttons[1].getString("url", ""), std::string("https://example.com/hub"));
    }
}

#ifdef _WIN32
LUM_TEST(DiscordPresence, answersIdlePingAndRestoresActivityAfterReconnect) {
    using namespace std::chrono_literals;
    const std::wstring prefix = L"\\\\.\\pipe\\zephyr-test-discord-" +
                                std::to_wstring(::GetCurrentProcessId()) + L"-";
    struct ServerPipe {
        explicit ServerPipe(const std::wstring& name)
            : handle(::CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX,
                                       PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_NOWAIT,
                                       1, 4096, 4096, 0, nullptr)) {}
        ~ServerPipe() { if (handle != INVALID_HANDLE_VALUE) ::CloseHandle(handle); }

        bool read(uint32_t expected, std::string& payload) const {
            const auto deadline = std::chrono::steady_clock::now() + 8s;
            const auto readExact = [&](char* output, DWORD size) {
                while (size > 0 && std::chrono::steady_clock::now() < deadline) {
                    DWORD count = 0;
                    if (::ReadFile(handle, output, size, &count, nullptr) && count > 0) {
                        output += count;
                        size -= count;
                    } else {
                        std::this_thread::sleep_for(10ms);
                    }
                }
                return size == 0;
            };
            uint32_t header[2] = {};
            if (!readExact(reinterpret_cast<char*>(header), sizeof(header)) ||
                header[0] != expected || header[1] > 4096) return false;
            payload.resize(header[1]);
            return readExact(payload.data(), header[1]);
        }

        bool write(uint32_t opcode, const std::string& payload) const {
            const uint32_t header[] = {opcode, static_cast<uint32_t>(payload.size())};
            std::string frame(reinterpret_cast<const char*>(header), sizeof(header));
            frame += payload;
            DWORD count = 0;
            return ::WriteFile(handle, frame.data(), static_cast<DWORD>(frame.size()), &count,
                               nullptr) && count == frame.size();
        }
        HANDLE handle;
    };
    const ServerPipe rejected(prefix + L"0");
    const ServerPipe accepted(prefix + L"1");
    LUM_CHECK(rejected.handle != INVALID_HANDLE_VALUE && accepted.handle != INVALID_HANDLE_VALUE);
    if (rejected.handle == INVALID_HANDLE_VALUE || accepted.handle == INVALID_HANDLE_VALUE) return;

    DiscordPresence presence(prefix);
    presence.start("12345");
    PresenceActivity activity;
    activity.details = "Persistent activity";
    presence.setActivity(activity);

    std::string payload;
    const bool rejectedFirst = rejected.read(0, payload) &&
                               rejected.write(2, R"({"code":4000,"message":"test rejection"})");
    LUM_CHECK(rejectedFirst);
    if (!rejectedFirst) return;

    const auto publish = [&] {
        if (!accepted.read(0, payload) ||
            !accepted.write(1, R"({"cmd":"DISPATCH","evt":"READY"})") ||
            !accepted.read(1, payload)) return false;
        const auto json = JsonValue::parse(payload);
        if (!json.hasValue()) return false;
        const auto nonce = json.value().getString("nonce", "");
        if (nonce.empty() || json.value()["args"]["activity"].getString("details", "") !=
                                 activity.details) return false;
        auto reply = JsonValue::object();
        reply.set("cmd", "SET_ACTIVITY");
        reply.set("nonce", nonce);
        return accepted.write(1, reply.dump(0));
    };
    const bool firstPublished = publish();
    LUM_CHECK(firstPublished);
    if (!firstPublished) return;

    const bool answered = accepted.write(3, "idle ping") && accepted.read(4, payload);
    LUM_CHECK(answered);
    if (!answered) return;
    LUM_CHECK_EQ(payload, std::string("idle ping"));
    LUM_CHECK(presence.connected());
    LUM_CHECK(::DisconnectNamedPipe(accepted.handle) != FALSE);
    // The next client can connect once the server end starts listening again.
    const bool listening = ::ConnectNamedPipe(accepted.handle, nullptr) ||
                           ::GetLastError() == ERROR_PIPE_LISTENING;
    LUM_CHECK(listening);
    if (listening) LUM_CHECK(publish());
}
#endif

LUM_TEST(Json, parseAndDump) {
    Result<JsonValue> parsed =
        JsonValue::parse(R"({"name":"zephyr","port":18080,"nested":{"on":true},"list":[1,2,3]})");
    LUM_CHECK(!parsed.hasError());

    const JsonValue& value = parsed.value();
    LUM_CHECK_EQ(value["name"].asString(), std::string("zephyr"));
    LUM_CHECK_EQ(value["port"].asInt(), int64_t{18080});
    LUM_CHECK(value["nested"]["on"].asBool());
    LUM_CHECK_EQ(value["list"].size(), size_t{3});
    LUM_CHECK_EQ(value["list"].at(2).asInt(), int64_t{3});
}

LUM_TEST(Json, escapesRoundTrip) {
    JsonValue value = JsonValue::object();
    value.set("text", JsonValue("line\nwith \"quotes\" and \\ backslash"));

    Result<JsonValue> parsed = JsonValue::parse(value.dump());
    LUM_CHECK(!parsed.hasError());
    LUM_CHECK_EQ(parsed.value()["text"].asString(),
                std::string("line\nwith \"quotes\" and \\ backslash"));
}

LUM_TEST(Json, rejectsMalformed) {
    LUM_CHECK(JsonValue::parse("{").hasError());
    LUM_CHECK(JsonValue::parse("{\"a\":}").hasError());
    LUM_CHECK(JsonValue::parse("").hasError());
    LUM_CHECK(JsonValue::parse("{\"a\":1}trailing").hasError());
}

LUM_TEST(Json, missingKeyIsNotFatal) {
    const JsonValue value = JsonValue::object();
    static_cast<void>(value);
    LUM_CHECK(value["absent"].isNull());
    LUM_CHECK_EQ(value["absent"].asInt(-5), int64_t{-5});
}

LUM_TEST(Config, defaultsAndOverrides) {
    Config config;
    config.resetToDefaults();
    LUM_CHECK_EQ(config.getInt("network.connect_timeout_ms", 0), int64_t{10000});
    LUM_CHECK(config.applyOverrides({{"network.connect_timeout_ms", "30000"},
                                     {"app.theme", "dark"}}).isOk());
    LUM_CHECK_EQ(config.getInt("network.connect_timeout_ms", 0), int64_t{30000});
    LUM_CHECK_EQ(config.getString("app.theme", ""), std::string("dark"));
}

LUM_TEST(Config, notifiesListener) {
    Config config;
    config.resetToDefaults();

    std::atomic<int> calls{0};
    std::string lastKey;
    config.setListener([&](std::string_view key, const JsonValue& value) {
        static_cast<void>(value);
        ++calls;
        lastKey = std::string(key);
    });

    config.setInt("bots.max_bots", 12);
    LUM_CHECK_EQ(calls.load(), 1);
    LUM_CHECK_EQ(lastKey, std::string("bots.max_bots"));

    config.setBool("bots.enabled", false);
    LUM_CHECK_EQ(calls.load(), 2);
}

LUM_TEST(Config, saveAndLoad) {
    TempDir dir("config");
    Config config;
    config.resetToDefaults();
    config.setInt("network.http_port", 20080);

    const std::string path = dir.path() + "/zephyr.json";
    LUM_CHECK(config.save(path).isOk());

    Config loaded;
    LUM_CHECK(loaded.load(path).isOk());
    LUM_CHECK_EQ(loaded.getInt("network.http_port", 0), int64_t{20080});
}

LUM_TEST(Storage, layoutAndPaths) {
    TempDir dir("storage");
    Storage storage(dir.path() + "/root");
    LUM_CHECK(storage.ensureLayout().isOk());

    LUM_CHECK(storage.exists(storage.configDir()));
    LUM_CHECK(storage.exists(storage.logsDir()));
    LUM_CHECK(storage.exists(storage.botsDir()));
    LUM_CHECK(storage.exists(storage.scriptsDir()));
    LUM_CHECK(storage.exists(storage.cacheDir()));
    LUM_CHECK(storage.exists(storage.dataDir()));
}

LUM_TEST(Storage, rejectsEscapingPaths) {
    Storage storage("/tmp/zephyr-root-test");
    LUM_CHECK(storage.isInsideRoot("config/zephyr.json"));
    LUM_CHECK(!storage.isInsideRoot("../outside.json"));
    LUM_CHECK(!storage.isInsideRoot("/etc/passwd"));
}

LUM_TEST(Storage, atomicWriteAndRead) {
    TempDir dir("storage-io");
    Storage storage(dir.path() + "/root");
    LUM_CHECK(storage.ensureLayout().isOk());

    const std::string path = storage.path("data/probe.txt");
    LUM_CHECK(storage.writeFileAtomic(path, "payload").isOk());

    std::string contents;
    LUM_CHECK(storage.readFile(path, contents).isOk());
    LUM_CHECK_EQ(contents, std::string("payload"));
    LUM_CHECK(storage.exists(path));

    LUM_CHECK(std::filesystem::remove(path));
    LUM_CHECK(!storage.exists(path));
}

LUM_TEST(Storage, setRootMovesDerivedPaths) {
    TempDir first("storage-root-a");
    TempDir second("storage-root-b");

    Storage storage(first.path());
    storage.setRoot(second.path());
    LUM_CHECK_EQ(storage.root(), second.path());
    LUM_CHECK_EQ(std::filesystem::path(storage.configDir()).generic_string(),
                 (std::filesystem::path(second.path()) / "config").generic_string());
}

LUM_TEST(EventBus, publishReachesSubscriber) {
    EventBus bus;
    std::atomic<int> received{0};
    std::string value;

    const EventBus::Subscription subscription =
        bus.subscribe(EventType::StatusChanged, [&](const Event& event) {
            ++received;
            value = static_cast<const StatusEvent&>(event).value;
        });
    LUM_CHECK(subscription.id != 0);

    bus.publish(std::make_shared<StatusEvent>("test", "running"));
    LUM_CHECK_EQ(received.load(), 1);
    LUM_CHECK_EQ(value, std::string("running"));

    LUM_CHECK(bus.unsubscribe(subscription.id));
    bus.publish(std::make_shared<StatusEvent>("test", "stopped"));
    LUM_CHECK_EQ(received.load(), 1);
    LUM_CHECK_EQ(bus.subscriberCount(), size_t{0});
}

LUM_TEST(EventBus, subscribeAllSeesEveryType) {
    EventBus bus;
    std::atomic<int> received{0};
    const EventBus::Subscription subscription = bus.subscribeAll([&](const Event&) { ++received; });

    bus.publish(std::make_shared<StatusEvent>("a", "x"));
    bus.publish(std::make_shared<BotEvent>(EventType::BotCreated, 1, "alpha"));
    LUM_CHECK_EQ(received.load(), 2);

    bus.unsubscribe(subscription.id);
}

LUM_TEST(EventBus, assignsIncreasingSequence) {
    EventBus bus;
    uint64_t previous = 0;
    const EventBus::Subscription subscription = bus.subscribeAll([&](const Event& event) {
        LUM_CHECK(event.sequence > previous);
        previous = event.sequence;
    });
    static_cast<void>(subscription);

    bus.publish(std::make_shared<StatusEvent>("a", "1"));
    bus.publish(std::make_shared<StatusEvent>("a", "2"));
    LUM_CHECK(previous > 0);
}

LUM_TEST(TaskManager, runsQueuedWork) {
    TaskManager tasks(2);
    tasks.start();
    LUM_CHECK(tasks.running());

    std::atomic<int> counter{0};
    for (int i = 0; i < 8; ++i) {
        LUM_CHECK(tasks.submit([&counter] { ++counter; }).isOk());
    }
    tasks.drain();
    LUM_CHECK_EQ(counter.load(), 8);
    LUM_CHECK_EQ(tasks.completed(), uint64_t{8});

    tasks.shutdown();
    LUM_CHECK(!tasks.running());
}

LUM_TEST(TaskManager, scheduledTaskRepeats) {
    TaskManager tasks(1);
    tasks.start();

    std::atomic<int> ticks{0};
    LUM_CHECK(tasks.schedule([&ticks] { ++ticks; }, "ticker", 10).isOk());

    for (int i = 0; i < 100 && ticks.load() < 2; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    tasks.unschedule("ticker");
    LUM_CHECK(ticks.load() >= 2);

    tasks.shutdown();
}

LUM_TEST(Error, carriesContext) {
    const Error error = Error(ErrorCode::INVALID_ARGUMENT, "bad value").with("key", "value");
    LUM_CHECK_EQ(error.code(), ErrorCode::INVALID_ARGUMENT);
    LUM_CHECK(error.toString().find("bad value") != std::string::npos);
    LUM_CHECK(error.toString().find("key") != std::string::npos);
}

LUM_TEST(Logger, sinksReceiveRecords) {
    Logger& logger = Logger::instance();
    logger.setLevel(LogLevel::Debug);
    logger.start();

    struct CountingSink : LogSink {
        std::atomic<int> count{0};
        void write(const LogRecord&) override { ++count; }
        void flush() override {}
        const char* name() const override { return "counting"; }
    };

    auto sink = std::make_shared<CountingSink>();
    logger.addSink(sink);
    LUM_INFO("test", "hello from the test suite");
    // Polled rather than asserted straight after drain(): the logger has its own
    // writer thread when started, so the record can still be in its queue at the
    // moment drain() returns. drain() only guarantees the queue it saw was
    // emptied, and the record that follows it lands in the next one.
    for (int attempt = 0; attempt < 200 && sink->count.load() == 0; ++attempt) {
        logger.drain();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    LUM_CHECK(sink->count.load() > 0);
    logger.removeSink("counting");
    logger.shutdown();
}

LUM_TEST(Update, comparesVersions) {
    LUM_CHECK(compareVersions("1.0.0", "1.0.0") == 0);
    LUM_CHECK(compareVersions("v1.0.1", "1.0.0") > 0);
    LUM_CHECK(compareVersions("1.0.0", "1.0.1") < 0);
    LUM_CHECK(compareVersions("1.2", "1.2.0") == 0);
    LUM_CHECK(compareVersions("1.2.0", "1.2.1") < 0);
    LUM_CHECK(compareVersions("0.10.0", "0.9.9") > 0);
    LUM_CHECK(compareVersions("2", "1.99.99") > 0);
    LUM_CHECK(compareVersions("1.0.0", "") > 0);
    LUM_CHECK(compareVersions("", "") == 0);
    // A trailing dot and junk digits must not change the ordering.
    LUM_CHECK(compareVersions("1.3.", "1.3.0") == 0);
    LUM_CHECK(compareVersions("1.3.x", "1.3.0") == 0);
}

LUM_TEST(Update, parsesManifest) {
    const Result<ReleaseInfo> info = parseReleaseInfo(R"({
        "version": "0.2.0",
        "notes": "https://example.invalid/notes",
        "published_at": 1750000000,
        "assets": [
            { "platform": "linux", "url": "https://example.invalid/l.tgz",
              "sha256": "ABCDEF" },
            { "platform": "windows", "url": "https://example.invalid/w.zip" }
        ]
    })");
    LUM_CHECK(info.hasValue());
    LUM_CHECK_EQ(info.value().version, std::string("0.2.0"));
    LUM_CHECK_EQ(info.value().notes, std::string("https://example.invalid/notes"));
    LUM_CHECK_EQ(info.value().publishedAt, int64_t{1750000000});
    LUM_CHECK_EQ(info.value().assets.size(), size_t{2});

    const ReleaseAsset* linux = info.value().assetFor("linux");
    LUM_CHECK(linux != nullptr);
    if (linux != nullptr) {
        LUM_CHECK_EQ(linux->url, std::string("https://example.invalid/l.tgz"));
        LUM_CHECK_EQ(linux->sha256, std::string("ABCDEF"));
    }
    LUM_CHECK(info.value().assetFor("plan9") == nullptr);

    // Assets missing a platform or url are dropped rather than half applied.
    const Result<ReleaseInfo> partial =
        parseReleaseInfo(R"({"version":"1.0.0","assets":[
            {"platform":"linux"},
            {"url":"https://example.invalid/x"},
            7
        ]})");
    LUM_CHECK(partial.hasValue());
    LUM_CHECK_EQ(partial.value().assets.size(), size_t{0});

    // A manifest without a version cannot be compared against anything.
    LUM_CHECK(parseReleaseInfo(R"({"assets":[]})").hasError());
    LUM_CHECK(parseReleaseInfo("[]").hasError());
    LUM_CHECK(parseReleaseInfo("{oops").hasError());
    LUM_CHECK_EQ(toString(UpdateState::Available), std::string("update available"));
    LUM_CHECK(currentPlatform() == "linux" || currentPlatform() == "windows" ||
              currentPlatform() == "macos");
}

namespace {

/// A throwaway RSA key pair generated once per process, the same policy the
/// LicenseTests suite uses: the tests never depend on the compiled production
/// key and never need the private key that lives with the license server.
struct ManifestTestKeys {
    std::string privateKey;
    std::string publicKey;

    static const ManifestTestKeys& instance() {
        static const ManifestTestKeys keys = [] {
            const zephyr::core::Result<std::pair<std::string, std::string>> pair =
                zephyr::crypto::generateRsaKeyPair(2048);
            if (pair.hasError()) {
                LUM_FAIL("could not generate a test RSA key pair: " << pair.error().toString());
            }
            return ManifestTestKeys{pair.value().first, pair.value().second};
        }();
        return keys;
    }

    /// Wraps a release JSON into the signed envelope the checker consumes:
    /// base64 payload, base64 RSASSA-PKCS1-SHA256 over the decoded payload.
    std::string envelope(std::string_view releaseJson) const {
        const zephyr::core::Result<std::vector<uint8_t>> signature =
            zephyr::crypto::signRsaSha256(releaseJson, privateKey);
        if (signature.hasError()) {
            LUM_FAIL("could not sign the test manifest: " << signature.error().toString());
        }
        const std::string json = std::string("{\"payload\":\"") +
                                 zephyr::core::base64Encode(std::vector<uint8_t>(
                                     releaseJson.begin(), releaseJson.end())) +
                                 "\",\"signature\":\"" +
                                 zephyr::core::base64Encode(signature.value()) + "\"}";
        return json;
    }
};

} // namespace

LUM_TEST(Update, signedManifestVerifiesAndTamperedOneIsRefused) {
    const ManifestTestKeys& keys = ManifestTestKeys::instance();
    const std::string release =
        R"({"version":"3.1.0","assets":[{"platform":"windows","url":"https://example.invalid/w.zip","sha256":"cd"}]})";

    // A correctly signed manifest parses, and both flags say so.
    const Result<ReleaseInfo> good = parseSignedRelease(keys.envelope(release), keys.publicKey);
    LUM_CHECK(good.hasValue());
    if (good.hasValue()) {
        LUM_CHECK(good.value().signedManifest);
        LUM_CHECK(good.value().signatureVerified);
        LUM_CHECK_EQ(good.value().version, std::string("3.1.0"));
        LUM_CHECK(good.value().assetFor("windows") != nullptr);
    }

    // One flipped byte inside the payload: the signature no longer matches,
    // and the manifest is refused whole instead of parsed.
    std::string tamperedEnvelope = keys.envelope(release);
    const size_t payloadStart = tamperedEnvelope.find("\"payload\":\"") + 11;
    // Flip one base64 character deep inside the payload (well past the JSON's
    // opening brace, so the payload stays parseable -- proving the refusal is
    // the signature's verdict, not a parse error).
    const size_t flipAt = payloadStart + 40;
    if (flipAt < tamperedEnvelope.size() && tamperedEnvelope[flipAt] != 'A') {
        tamperedEnvelope[flipAt] = 'A';
    } else if (flipAt < tamperedEnvelope.size()) {
        tamperedEnvelope[flipAt] = 'B';
    }
    const Result<ReleaseInfo> tampered =
        parseSignedRelease(tamperedEnvelope, keys.publicKey);
    LUM_CHECK(tampered.hasError());
    if (tampered.hasError()) {
        LUM_CHECK(tampered.error().code() == ErrorCode::UPDATE_MANIFEST_SIGNATURE_INVALID);
    }

    // A signed envelope verified against the WRONG key is refused too: a
    // manifest an attacker signed with their own key is worth nothing here.
    const zephyr::core::Result<std::pair<std::string, std::string>> other =
        zephyr::crypto::generateRsaKeyPair(2048);
    LUM_CHECK(other.hasValue());
    if (other.hasValue()) {
        const Result<ReleaseInfo> foreign =
            parseSignedRelease(keys.envelope(release), other.value().second);
        LUM_CHECK(foreign.hasError());
        if (foreign.hasError()) {
            LUM_CHECK(foreign.error().code() == ErrorCode::UPDATE_MANIFEST_SIGNATURE_INVALID);
        }
    }

    // A legacy unsigned manifest still parses for availability, but it is
    // flagged as never verified.
    const Result<ReleaseInfo> unsignedManifest = parseSignedRelease(release, keys.publicKey);
    LUM_CHECK(unsignedManifest.hasValue());
    if (unsignedManifest.hasValue()) {
        LUM_CHECK(!unsignedManifest.value().signedManifest);
        LUM_CHECK(!unsignedManifest.value().signatureVerified);
        LUM_CHECK_EQ(unsignedManifest.value().version, std::string("3.1.0"));
    }

    // Garbage base64 in either field is a signature failure, not a crash.
    LUM_CHECK(parseSignedRelease(R"({"payload":"!!!not base64!!!","signature":"ab"})", keys.publicKey)
                  .hasError());
}



LUM_TEST(Update, staysDisabledWithoutManifest) {
    TaskManager tasks;
    tasks.start();
    zephyr::net::HttpClient http;
    EventBus bus;
    UpdateChecker checker(&tasks, &http, &bus);

    LUM_CHECK(checker.state() == UpdateState::Idle);
    LUM_CHECK(!checker.updateAvailable());
    LUM_CHECK(!checker.release().has_value());

    const Status result = checker.checkNow();
    LUM_CHECK(!result.isOk());
    LUM_CHECK(result.error().code() == ErrorCode::UPDATE_DISABLED);
    LUM_CHECK(checker.state() == UpdateState::Disabled);
    // The installed version defaults to the build version, never empty.
    LUM_CHECK(!checker.currentVersion().empty());
    LUM_CHECK_EQ(checker.manifestUrl(), std::string());

    // An explicit manifest plus a zero interval would let a real request through,
    // so only the plumbing is exercised here: no socket is opened.
    checker.setManifestUrl("https://example.invalid/manifest.json");
    checker.setCurrentVersion("9.9.9");
    LUM_CHECK_EQ(checker.manifestUrl(), std::string("https://example.invalid/manifest.json"));
    LUM_CHECK_EQ(checker.currentVersion(), std::string("9.9.9"));
    LUM_CHECK(!checker.updateAvailable());

    tasks.shutdown();
}

namespace {

/// Loopback HTTP origin that answers every request with a fixed body. The
/// updater test must not reach the network, so the manifest is served locally.
class ManifestServer {
public:
    explicit ManifestServer(std::string body) : body_(std::move(body)) {
        socket_ = std::make_unique<zephyr::net::TcpSocket>();
        if (!socket_->listen("127.0.0.1", 0, 4).isOk()) {
            return;
        }
        port_ = socket_->localPort();
        running_ = true;
        thread_ = std::thread([this] { loop(); });
    }

    ~ManifestServer() { stop(); }

    void stop() {
        running_ = false;
        if (thread_.joinable()) {
            thread_.join();
        }
        if (socket_) {
            socket_->close();
            socket_.reset();
        }
    }

    [[nodiscard]] bool running() const { return running_; }
    [[nodiscard]] uint16_t port() const { return port_; }
    [[nodiscard]] std::string url() const {
        return "http://127.0.0.1:" + std::to_string(port_) + "/manifest.json";
    }

private:
    void loop() {
        while (running_) {
            Result<zephyr::net::TcpSocketPtr> accepted = socket_->accept();
            if (accepted.hasError() || !accepted.value()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            std::unique_ptr<zephyr::net::TcpSocket> client = std::move(accepted.value());
            std::array<uint8_t, 1024> buffer{};
            std::string head;
            while (head.find("\r\n\r\n") == std::string::npos) {
                Result<size_t> read = client->receiveBlocking(buffer, 2000);
                if (read.hasError() || read.value() == 0) {
                    break;
                }
                head.append(reinterpret_cast<const char*>(buffer.data()), read.value());
            }
            const std::string response =
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                std::to_string(body_.size()) + "\r\nConnection: close\r\n\r\n" + body_;
            static_cast<void>(client->sendBlocking(
                std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(response.data()),
                                         response.size()),
                2000));
            client->close();
        }
    }

    std::string body_;
    std::unique_ptr<zephyr::net::TcpSocket> socket_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    uint16_t port_ = 0;
};

} // namespace

LUM_TEST(Update, checkerTrustsOnlyVerifiedManifests) {
    const ManifestTestKeys& keys = ManifestTestKeys::instance();
    const std::string release = R"({"version":"9.9.0"})";

    // An END-TO-END run: the checker fetches a signed envelope over HTTP from
    // the loopback server and only then reports the release as trusted. This
    // is the production verification path, not just the parser.
    ManifestServer server(keys.envelope(release));
    LUM_CHECK(server.running());

    TaskManager tasks;
    tasks.start();
    zephyr::net::HttpClient http;
    EventBus bus;
    UpdateChecker checker(&tasks, &http, &bus);
    checker.setCurrentVersion("0.1.0");
    checker.setManifestPublicKey(keys.publicKey);
    checker.setManifestUrl(server.url());
    checker.setMinimumInterval(0);
    LUM_CHECK(checker.checkNow().isOk());
    for (int i = 0; i < 200 && checker.state() == UpdateState::Checking; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    LUM_CHECK(checker.state() == UpdateState::Available);
    LUM_CHECK(checker.signatureTrusted());
    tasks.shutdown();
}

LUM_TEST(Update, reportsNewerReleaseFromManifest) {
    ManifestServer server(R"({"version":"2.5.0","notes":"notes",
        "assets":[{"platform":"linux","url":"http://127.0.0.1/x","sha256":"ab"}]})");
    LUM_CHECK(server.running());

    TaskManager tasks;
    tasks.start();
    zephyr::net::HttpClient http;
    EventBus bus;
    UpdateChecker checker(&tasks, &http, &bus);
    checker.setCurrentVersion("0.1.0");
    checker.setManifestUrl(server.url());
    // A long interval, not zero: the point of the second half of this test is
    // that a check inside the interval is served from the cache rather than
    // hitting the server. With the interval at zero the check does run again,
    // which stamps a fresh time, and whether the assertion then passes depends on
    // whether the wall clock crossed a second in between. That is the flake this
    // test used to have, roughly one run in six.
    constexpr uint64_t kIntervalSeconds = 3600;
    checker.setMinimumInterval(kIntervalSeconds);

    LUM_CHECK(checker.checkNow().isOk());
    // The worker owns the result, so the assertion polls instead of assuming it
    // has already landed.
    for (int i = 0; i < 200 && checker.state() == UpdateState::Checking; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    LUM_CHECK(checker.state() == UpdateState::Available);
    LUM_CHECK(checker.updateAvailable());
    LUM_CHECK(!checker.lastError());
    const std::optional<ReleaseInfo> release = checker.release();
    LUM_CHECK(release.has_value());
    if (release.has_value()) {
        LUM_CHECK_EQ(release->version, std::string("2.5.0"));
        LUM_CHECK_EQ(release->notes, std::string("notes"));
        LUM_CHECK(release->assetFor("linux") != nullptr);
        LUM_CHECK(release->assetFor("windows") == nullptr);
    }
    LUM_CHECK(checker.lastCheckUnix() > 0);

    // A second check inside the interval must not touch the server again.
    const int64_t checkedAt = checker.lastCheckUnix();
    LUM_CHECK(checker.checkNow().isOk());
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    LUM_CHECK_EQ(checker.lastCheckUnix(), checkedAt);
    LUM_CHECK(checker.state() == UpdateState::Available);

    tasks.shutdown();
}

LUM_TEST(Update, acceptsOlderManifestAsUpToDate) {
    ManifestServer server(R"({"version":"0.0.1"})");
    LUM_CHECK(server.running());

    TaskManager tasks;
    tasks.start();
    zephyr::net::HttpClient http;
    EventBus bus;
    UpdateChecker checker(&tasks, &http, &bus);
    checker.setCurrentVersion("1.2.3");
    checker.setManifestUrl(server.url());
    checker.setMinimumInterval(0);
    LUM_CHECK(checker.checkNow().isOk());
    for (int i = 0; i < 200 && checker.state() == UpdateState::Checking; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    LUM_CHECK(checker.state() == UpdateState::UpToDate);
    LUM_CHECK(!checker.updateAvailable());
    LUM_CHECK(!checker.release().has_value());

    tasks.shutdown();
}

LUM_TEST(Update, reportsMalformedManifest) {
    ManifestServer server("this is not json");
    LUM_CHECK(server.running());

    TaskManager tasks;
    tasks.start();
    zephyr::net::HttpClient http;
    EventBus bus;
    UpdateChecker checker(&tasks, &http, &bus);
    checker.setManifestUrl(server.url());
    checker.setMinimumInterval(0);
    LUM_CHECK(checker.checkNow().isOk());
    for (int i = 0; i < 200 && checker.state() == UpdateState::Checking; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    LUM_CHECK(checker.state() == UpdateState::Failed);
    LUM_CHECK(!checker.updateAvailable());
    LUM_CHECK(checker.lastError().code() == ErrorCode::UPDATE_MANIFEST_MALFORMED);
    // A failed check is never fatal, and the reason is recoverable.
    LUM_CHECK(checker.lastError().recovery() == Recovery::Fallback);

    tasks.shutdown();
}

LUM_TEST(Features, developmentUnlocksEverythingPaidTiersUnlock) {
    // The comparison in `has` is `edition >= required`, so the enum order *is*
    // the permission model. Development sat at 0 once, which put it below Free
    // and made a development build with a valid Pro license fail every feature
    // check, including bots.
    const FeatureFlags development{Edition::Development};
    LUM_CHECK(development.has(Feature::Core));
    LUM_CHECK(development.has(Feature::SingleBot));
    LUM_CHECK(development.has(Feature::Automation));
    LUM_CHECK(development.has(Feature::MultiBot));
    // Every feature, not a sample of them.
    for (int i = 0; i < static_cast<int>(Feature::Count); ++i) {
        LUM_CHECK(development.has(static_cast<Feature>(i)));
    }
}

LUM_TEST(Features, eachTierUnlocksOnlyWhatItPaysFor) {
    const FeatureFlags free{Edition::Free};
    LUM_CHECK(free.has(Feature::Core));
    LUM_CHECK(free.has(Feature::SingleBot));
    LUM_CHECK(!free.has(Feature::Automation));
    LUM_CHECK(!free.has(Feature::WorldViewer));
    LUM_CHECK(!free.has(Feature::MultiBot));

    const FeatureFlags pro{Edition::Pro};
    LUM_CHECK(pro.has(Feature::SingleBot));
    LUM_CHECK(pro.has(Feature::ItemDatabase));
    LUM_CHECK(pro.has(Feature::Automation));
    LUM_CHECK(pro.has(Feature::WorldViewer));
    LUM_CHECK(!pro.has(Feature::AdvancedScripting));
    LUM_CHECK(!pro.has(Feature::MultiBot));

    const FeatureFlags ultimate{Edition::Ultimate};
    LUM_CHECK(ultimate.has(Feature::MultiBot));
    LUM_CHECK(ultimate.has(Feature::AdvancedScripting));
    LUM_CHECK(ultimate.has(Feature::WorldExport));
}

LUM_TEST(Features, anOverrideBeatsTheEdition) {
    FeatureFlags free{Edition::Free};
    LUM_CHECK(!free.has(Feature::MultiBot));
    free.override(Feature::MultiBot, true);
    LUM_CHECK(free.overridden(Feature::MultiBot));
    LUM_CHECK(free.has(Feature::MultiBot));
    // Overriding one feature must not touch the rest. Automation is Free-tier
    // (any active license may use it), so a Free edition already has it; only
    // an explicit override entry is absent.
    LUM_CHECK(!free.overridden(Feature::Automation));
    LUM_CHECK(free.has(Feature::Automation));
    LUM_CHECK(free.has(Feature::SingleBot));

    // An override can also take a capability away, which is how a free license
    // is tested under a development build.
    free.override(Feature::SingleBot, false);
    LUM_CHECK(!free.has(Feature::SingleBot));
    free.override(Feature::SingleBot, true);
    LUM_CHECK(free.has(Feature::SingleBot));

    // Setting an edition clears the overrides, so a license activation cannot
    // leave a capability switched on that the new edition does not pay for.
    free.setEdition(Edition::Free);
    LUM_CHECK(!free.overridden(Feature::MultiBot));
    LUM_CHECK(!free.has(Feature::MultiBot));
}

LUM_TEST(Features, editionNamesRoundTrip) {
    // The payload carries the name, not the number, so a reorder cannot break
    // a stored license. This is what makes the enum order safe to change.
    LUM_CHECK_EQ(std::string(toString(Edition::Free)), std::string("free"));
    LUM_CHECK_EQ(std::string(toString(Edition::Pro)), std::string("pro"));
    LUM_CHECK_EQ(std::string(toString(Edition::Ultimate)), std::string("ultimate"));
    LUM_CHECK_EQ(std::string(toString(Edition::Development)), std::string("development"));
}

#ifndef _WIN32

LUM_TEST(CrashHandler, writesReportAndReraisesSignal) {
    // The child re-executes this binary and crashes on purpose. Spawning beats
    // fork() here: the suite runs tests that own worker threads, and forking a
    // multithreaded process only to unwind inside a signal handler can deadlock
    // on a lock that was held at fork time.
    const std::filesystem::path directory =
        std::filesystem::temp_directory_path() / "zephyr-crash-test";
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    std::filesystem::create_directories(directory, ignored);

    // The child branch: install, then fault. Reaching any code after raise() is
    // itself a failure of the handler.
    if (std::getenv("ZEPHYR_CRASH_CHILD") != nullptr) {
        CrashHandler::install(directory.string());
        std::fflush(nullptr);
        std::raise(SIGSEGV);
        return;
    }

    const std::filesystem::path self = std::filesystem::absolute(g_argv0);
    const pid_t child = ::fork();
    if (child == 0) {
        ::setenv("ZEPHYR_CRASH_CHILD", "1", 1);
        // The harness takes the filter as a positional argument, so without it
        // the child would run the whole suite and exit normally.
        ::execl(self.c_str(), self.c_str(), "CrashHandler.writesReport", nullptr);
        ::_exit(127);
    }
    LUM_CHECK(child > 0);

    int status = 0;
    LUM_CHECK(::waitpid(child, &status, 0) == child);
    // The handler must re-raise with the default disposition, so the child still
    // dies from SIGSEGV rather than exiting cleanly.
    LUM_CHECK(WIFSIGNALED(status));
    LUM_CHECK(WTERMSIG(status) == SIGSEGV);

    bool found = false;
    std::string body;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        if (entry.path().filename().string().rfind("zephyr-crash-", 0) == 0) {
            found = true;
            std::ifstream stream(entry.path());
            body.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
        }
    }
    LUM_CHECK(found);
    LUM_CHECK(body.find("SIGSEGV") != std::string::npos);
    LUM_CHECK(body.find("fatal signal") != std::string::npos);
    // A trace with at least one frame means backtrace() was warmed at install
    // time and re-rendered on the faulting stack.
    LUM_CHECK(body.find("\nstack:\n#0") != std::string::npos);

    // The path is composed in install() and dropped in uninstall(), so it is
    // only meaningful while a handler is actually armed.
    CrashHandler::install(directory.string());
    LUM_CHECK(!CrashHandler::lastReportPath().empty());
    CrashHandler::uninstall();
    LUM_CHECK(CrashHandler::lastReportPath().empty());
}

#else

LUM_TEST(CrashHandler, writesReportWithStackTraceAndMinidump) {
    // The child re-executes this binary with --crash, which installs the handler
    // and dereferences null. The parent verifies the report contains stack trace,
    // registers, modules, and that a minidump file was written.
    const std::filesystem::path directory =
        std::filesystem::temp_directory_path() / "zephyr-crash-test-win";
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    std::filesystem::create_directories(directory, ignored);

    // The child branch: install, then crash on purpose.
    if (std::getenv("ZEPHYR_CRASH_CHILD") != nullptr) {
        CrashHandler::install(directory.string());
        // The emergency hook is what tells the game servers the sessions are
        // closing; the marker file is how the parent can prove it ran from the
        // crash path at all.
        CrashHandler::setEmergencyShutdown([&directory] {
            const std::string marker = (directory / "emergency-ran.txt").string();
            FILE* file = std::fopen(marker.c_str(), "wb");
            if (file != nullptr) {
                std::fputs("ran", file);
                std::fclose(file);
            }
        });
        std::fflush(nullptr);
        volatile int* nothing = nullptr;
        *nothing = 1;
        std::abort();
    }

    const std::filesystem::path self = std::filesystem::absolute(g_argv0);
    
    // Build the command line: the child needs the environment variable set.
    std::string cmdLine = "\"" + self.string() + "\" CrashHandler.writesReport";
    
    // Set the environment variable for the child.
    ::SetEnvironmentVariableA("ZEPHYR_CRASH_CHILD", "1");
    
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    
    const BOOL created = ::CreateProcessA(
        nullptr,
        const_cast<char*>(cmdLine.c_str()),
        nullptr, nullptr, FALSE,
        0, nullptr, nullptr,
        &si, &pi);
    
    LUM_CHECK(created);
    
    // Wait for the child to crash.
    ::WaitForSingleObject(pi.hProcess, INFINITE);
    
    DWORD exitCode = 0;
    ::GetExitCodeProcess(pi.hProcess, &exitCode);
    
    ::CloseHandle(pi.hProcess);
    ::CloseHandle(pi.hThread);
    
    // The child should have crashed (non-zero exit code).
    LUM_CHECK(exitCode != 0);
    
    // Clear the environment variable.
    ::SetEnvironmentVariableA("ZEPHYR_CRASH_CHILD", nullptr);
    
    // Verify the crash report was written.
    bool foundReport = false;
    bool foundMinidump = false;
    std::string reportBody;
    
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        const std::string filename = entry.path().filename().string();
        if (filename.rfind("zephyr-crash-", 0) == 0) {
            if (filename.find(".txt") != std::string::npos) {
                foundReport = true;
                std::ifstream stream(entry.path());
                reportBody.assign(std::istreambuf_iterator<char>(stream),
                                 std::istreambuf_iterator<char>());
            } else if (filename.find(".dmp") != std::string::npos) {
                foundMinidump = true;
            }
        }
    }
    
    LUM_CHECK(foundReport);
    LUM_CHECK(foundMinidump);
    
    // Verify the report contains the expected sections.
    LUM_CHECK(reportBody.find("fatal exception") != std::string::npos);
    LUM_CHECK(reportBody.find("exception:") != std::string::npos);
    LUM_CHECK(reportBody.find("ACCESS_VIOLATION") != std::string::npos);
    LUM_CHECK(reportBody.find("registers:") != std::string::npos);
    LUM_CHECK(reportBody.find("stack:") != std::string::npos);
    LUM_CHECK(reportBody.find("modules:") != std::string::npos);
    
    // Verify at least one stack frame was captured.
    LUM_CHECK(reportBody.find("#0") != std::string::npos);

    // The emergency hook ran before the report: a crashed app must not leave its
    // bots looking online until the server's own timeout.
    LUM_CHECK(std::filesystem::exists(directory / "emergency-ran.txt"));
    
    // Verify register state was captured (x64 or x86).
    LUM_CHECK(reportBody.find("rip=") != std::string::npos ||
              reportBody.find("eip=") != std::string::npos);
    
    // The report path is composed by the handler as it writes, not by
    // install(), so this process - which did not crash - has none recorded even
    // though the child's files are on disk above. The assertions here are the
    // lifetime rule: uninstall() leaves nothing behind.
    CrashHandler::install(directory.string());
    CrashHandler::uninstall();
    LUM_CHECK(CrashHandler::lastReportPath().empty());
    LUM_CHECK(CrashHandler::lastMinidumpPath().empty());
}

#endif

// ---------------------------------------------------------------------------
// Login gate
//
// The gate's schedule is verified with an injected clock and an injected wait,
// so the policy is checked in microseconds instead of by spending 15 real
// seconds on a backoff. The two together are what make the timing assertions
// meaningful: the clock is the only source of "now" the gate reads, and the wait
// is how a deadline becomes elapsed time.
// ---------------------------------------------------------------------------

namespace {

/// A clock the test moves by hand, plus a wait that advances it.
class FakeClock {
public:
    ClockFn clock() {
        return [this] { return now_; };
    }

    WaitFn wait() {
        return [this](std::unique_lock<std::mutex>& lock,
                      std::chrono::steady_clock::time_point deadline,
                      const std::function<bool()>& done) {
            static_cast<void>(lock);
            waits_.push_back(deadline);
            // A wait that is asked for but never satisfied means the gate is
            // spinning on a turn that will not come. With a real clock that is a
            // hang; here it would be an instant infinite loop, so it is turned
            // into a failure instead.
            if (++waitBudget_ > kWaitBudget) {
                throw ::zephyr::testing::Failure{
                    "the gate waited far more times than the policy allows"};
            }
            if (deadline > now_) {
                now_ = deadline;
            }
            if (done()) {
                return;
            }
        };
    }

    static constexpr int kWaitBudget = 64;

    [[nodiscard]] std::chrono::steady_clock::time_point now() const { return now_; }
    [[nodiscard]] size_t waits() const { return waits_.size(); }

private:
    std::chrono::steady_clock::time_point now_{};
    std::vector<std::chrono::steady_clock::time_point> waits_;
    int waitBudget_ = 0;
};

} // namespace

LUM_TEST(LoginGate, firstAttemptIsGrantedWithNoWait) {
    FakeClock fake;
    LoginGate gate(LoginGate::Policy{}, fake.clock(), fake.wait());
    LUM_CHECK(gate.acquire() == LoginGateDecision::Proceed);
    LUM_CHECK_EQ(gate.stats().attempts, uint32_t{1});
    // Nothing to pace against yet, so no wait was requested at all.
    LUM_CHECK_EQ(fake.waits(), size_t{0});
}

LUM_TEST(LoginGate, secondAttemptQueuesBehindAnUnreportedTurn) {
    // The turn is held until it is reported, so a second acquire has to wait even
    // though nothing has failed. That is the serialisation: it is what stops N
    // bots logging in at the same instant.
    //
    // The wait itself is checked by the thread below, which is only released once
    // the first turn is reported. The fake clock cannot express "wait until the
    // other thread reports" without inventing an event, so this one test uses a
    // real thread and a real condition instead.
    LoginGate gate;
    std::mutex mutex;
    std::condition_variable_any released;
    bool held = false;
    bool secondWent = false;

    LUM_CHECK(gate.acquire() == LoginGateDecision::Proceed);

    std::thread waiter([&] {
        const LoginGateDecision decision = gate.acquire();
        {
            const std::lock_guard lock(mutex);
            secondWent = true;
        }
        released.notify_all();
        gate.report(LoginFailure::None);
        static_cast<void>(decision);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    {
        const std::lock_guard lock(mutex);
        // Still waiting: the first turn was never handed back.
        LUM_CHECK(!secondWent);
        held = true;
    }
    static_cast<void>(held);
    gate.report(LoginFailure::None);
    waiter.join();
    const std::lock_guard lock(mutex);
    LUM_CHECK(secondWent);
}

LUM_TEST(LoginGate, successResetsTheBackoff) {
    FakeClock fake;
    LoginGate gate(LoginGate::Policy{}, fake.clock(), fake.wait());
    LUM_CHECK(gate.acquire() == LoginGateDecision::Proceed);
    gate.report(LoginFailure::Other);
    gate.report(LoginFailure::None);
    LUM_CHECK_EQ(gate.stats().transientFailures, uint32_t{0});
    LUM_CHECK(gate.acquire() == LoginGateDecision::Proceed);
}

LUM_TEST(LoginGate, backsOffThreeSecondsThenFifteen) {
    FakeClock fake;
    LoginGate::Policy policy;
    policy.maxTransientAttempts = 100; // keep the refusal out of this test
    LoginGate gate(policy, fake.clock(), fake.wait());

    // The wait is charged to the *next* acquire, not to report: report only
    // records the failure and sets the deadline. That split is deliberate, and
    // this test is what pins it down.
    //
    // Two failures at the short wait, then the escalated one from the third. The
    // values are the ones GTBot-JS converged on; shortening them trades a faster
    // recovery for an account that gets soft-blocked.
    LUM_CHECK(gate.acquire() == LoginGateDecision::Proceed);
    gate.report(LoginFailure::Other);

    const auto start = fake.now();
    LUM_CHECK(gate.acquire() == LoginGateDecision::Proceed);
    LUM_CHECK(fake.now() - start >= std::chrono::seconds(3));
    gate.report(LoginFailure::Other);

    const auto afterSecond = fake.now();
    LUM_CHECK(gate.acquire() == LoginGateDecision::Proceed);
    LUM_CHECK(fake.now() - afterSecond >= std::chrono::seconds(3));
    gate.report(LoginFailure::Other);

    // The escalation is keyed on the count of consecutive failures, so the third
    // report is what sets the long wait. Two failures buy two quick retries; a
    // third means the short wait is not working.
    const auto afterThird = fake.now();
    LUM_CHECK(gate.acquire() == LoginGateDecision::Proceed);
    LUM_CHECK(fake.now() - afterThird >= std::chrono::seconds(15));
}

LUM_TEST(LoginGate, refusesAfterTooManyTransientFailures) {
    FakeClock fake;
    LoginGate::Policy policy;
    policy.maxTransientAttempts = 4;
    LoginGate gate(policy, fake.clock(), fake.wait());
    for (uint32_t attempt = 0; attempt < 4; ++attempt) {
        LUM_CHECK(gate.acquire() == LoginGateDecision::Proceed);
        gate.report(LoginFailure::Other);
    }
    // The fifth is refused rather than attempted: continuing is what escalates a
    // transient problem into a locked account.
    LUM_CHECK(gate.acquire() == LoginGateDecision::RefuseExhausted);
}

LUM_TEST(LoginGate, softBlockWaitsSixtySecondsAndCountsAStrike) {
    FakeClock fake;
    LoginGate::Policy policy;
    policy.maxSoftBlockStrikes = 3;
    policy.maxTransientAttempts = 100;
    LoginGate gate(policy, fake.clock(), fake.wait());

    LUM_CHECK(gate.acquire() == LoginGateDecision::Proceed);
    const auto before = fake.now();
    gate.report(LoginFailure::RateLimited);
    // report only records the strike; the wait is charged to the next acquire,
    // which is where the caller actually finds out how long it has to stop.
    LUM_CHECK(fake.now() == before);
    LUM_CHECK_EQ(gate.stats().softBlocks, uint32_t{1});

    const auto strikeTime = fake.now();
    LUM_CHECK(gate.acquire() == LoginGateDecision::ProceedAfterSoftBlock);
    // The 60 s is not padding. It is the value GTBot-JS arrived at after getting
    // itself soft-blocked with a shorter one, and lowering it is how a soft block
    // becomes a 24 hour lock.
    LUM_CHECK(fake.now() - strikeTime >= std::chrono::seconds(60));
}

LUM_TEST(LoginGate, refusesAfterThreeSoftBlocks) {
    FakeClock fake;
    LoginGate::Policy policy;
    policy.maxSoftBlockStrikes = 3;
    policy.maxTransientAttempts = 100;
    LoginGate gate(policy, fake.clock(), fake.wait());

    // The first attempt has no strike behind it, so it goes straight through.
    LUM_CHECK(gate.acquire() == LoginGateDecision::Proceed);
    gate.report(LoginFailure::RateLimited);
    for (uint32_t strike = 1; strike < 3; ++strike) {
        LUM_CHECK(gate.acquire() == LoginGateDecision::ProceedAfterSoftBlock);
        gate.report(LoginFailure::RateLimited);
    }
    // The fourth is not attempted. The server is asking for space, and a fourth
    // try inside the soft block is exactly what turns it into a hard lock.
    LUM_CHECK(gate.acquire() == LoginGateDecision::RefuseSoftBlocked);
}

LUM_TEST(LoginGate, terminalRefusalsDoNotPaceRetries) {
    FakeClock fake;
    LoginGate gate(LoginGate::Policy{}, fake.clock(), fake.wait());
    for (const LoginFailure failure : {LoginFailure::Exhausted, LoginFailure::WrongCredentials}) {
        LUM_CHECK(gate.acquire() == LoginGateDecision::Proceed);
        const auto before = fake.now();
        gate.report(failure);
        // A wrong password is an answer, not a transient failure: waiting 3 s and
        // asking again just locks an account the bot simply cannot use.
        LUM_CHECK(fake.now() == before);
    }
    LUM_CHECK_EQ(gate.stats().fatalFailures, uint32_t{2});
    // And the next attempt goes straight through, because neither refusal counts
    // toward the transient budget.
    LUM_CHECK(gate.acquire() == LoginGateDecision::Proceed);
}

LUM_TEST(LoginGate, aStopCancelsTheWaitAndSpendsNoAttempt) {
    // Pressing Stop while a bot waits its turn used to be invisible: the gate
    // kept sleeping out the soft block and then handed out a login the user had
    // already cancelled. The cancel predicate is what makes the wait end there,
    // and a cancelled wait must leave the pacing exactly as it found it -- a
    // stopped login is not a failed login.
    FakeClock fake;
    LoginGate gate(LoginGate::Policy{}, fake.clock(), fake.wait());
    LUM_CHECK(gate.acquire() == LoginGateDecision::Proceed);
    gate.report(LoginFailure::RateLimited); // 60 s soft block, turn released
    const size_t waitsBefore = fake.waits();

    LUM_CHECK(gate.acquire([] { return true; }) == LoginGateDecision::Cancelled);
    LUM_CHECK_EQ(gate.stats().attempts, uint32_t{1});
    LUM_CHECK_EQ(fake.waits(), waitsBefore);

    // The turn was not taken, so the next caller still gets its own.
    LUM_CHECK(gate.acquire() == LoginGateDecision::ProceedAfterSoftBlock);
    LUM_CHECK_EQ(gate.stats().attempts, uint32_t{2});
}

LUM_TEST(LoginGate, resetClearsTheStrikes) {
    FakeClock fake;
    LoginGate::Policy policy;
    policy.maxSoftBlockStrikes = 2;
    LoginGate gate(policy, fake.clock(), fake.wait());
    LUM_CHECK(gate.acquire() == LoginGateDecision::Proceed);
    gate.report(LoginFailure::RateLimited);
    LUM_CHECK(gate.acquire() == LoginGateDecision::ProceedAfterSoftBlock);
    gate.report(LoginFailure::RateLimited);
    LUM_CHECK(gate.acquire() == LoginGateDecision::RefuseSoftBlocked);
    // A user forcing a fresh start is the intended way out.
    gate.reset();
    LUM_CHECK_EQ(gate.stats().softBlocks, uint32_t{0});
    LUM_CHECK(gate.acquire() == LoginGateDecision::Proceed);
}

LUM_TEST(LoginGate, serialisesConcurrentAttempts) {
    // The property that matters with many bots: at no point are two attempts in
    // flight. Each thread claims the turn and reports it back, and an overlap
    // would mean the account is being hammered from several places at once.
    std::atomic<int> inFlight{0};
    std::atomic<int> overlaps{0};
    std::atomic<int> granted{0};
    std::mutex logMutex;

    LoginGate gate;
    std::vector<std::thread> bots;
    for (int index = 0; index < 8; ++index) {
        bots.emplace_back([&] {
            const LoginGateDecision decision = gate.acquire();
            if (decision != LoginGateDecision::Proceed &&
                decision != LoginGateDecision::ProceedAfterSoftBlock) {
                return;
            }
            {
                const std::lock_guard lock(logMutex);
                if (inFlight.fetch_add(1) != 0) {
                    ++overlaps;
                }
                ++granted;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            {
                const std::lock_guard lock(logMutex);
                inFlight.fetch_sub(1);
            }
            gate.report(LoginFailure::None);
        });
    }
    for (std::thread& bot : bots) {
        bot.join();
    }
    LUM_CHECK_EQ(overlaps.load(), 0);
    LUM_CHECK_EQ(granted.load(), 8);
}

LUM_TEST(LoginGate, differentLanesRaceWhileOneLaneSerialises) {
    // A bot behind its own proxy leaves from its own address, so it shares no
    // burst with a bot behind another proxy. The gate paces per exit address:
    // lane A and lane B overlap freely, while two acquirers in lane A still
    // serialise behind each other.
    LoginGate gate;
    std::atomic<int> overlaps{0};
    std::atomic<int> inFlightA{0};
    std::atomic<int> inFlightB{0};
    const auto worker = [&](const std::string& lane, std::atomic<int>& inFlight) {
        const LoginGateDecision decision = gate.acquire(lane);
        if (decision != LoginGateDecision::Proceed &&
            decision != LoginGateDecision::ProceedAfterSoftBlock) {
            return;
        }
        if (inFlight.fetch_add(1) != 0) {
            ++overlaps;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        inFlight.fetch_sub(1);
        gate.report(lane, LoginFailure::None);
    };
    std::vector<std::thread> bots;
    bots.emplace_back(worker, "proxy-a:1080:u1", std::ref(inFlightA));
    bots.emplace_back(worker, "proxy-a:1080:u1", std::ref(inFlightA));
    bots.emplace_back(worker, "proxy-b:1080:u2", std::ref(inFlightB));
    for (std::thread& bot : bots) {
        bot.join();
    }
    // Lane A serialised (no overlap there); lane B overlapped lane A freely --
    // if B had queued behind A, the total would still pass the overlap check,
    // so the real pin is only the serialisation within A, plus that all three
    // completed. Cross-lane parallelism is the absence of waiting: measured
    // by lanes not blocking each other, which the fake-clock burst test below
    // pins deterministically.
    LUM_CHECK_EQ(overlaps.load(), 0);
}

LUM_TEST(LoginGate, aBackoffInOneLaneDoesNotDelayAnother) {
    // Deterministic version of the lane rule: lane A's short backoff is owed
    // to A's address only. Lane B's first acquire sees no wait at all, while
    // lane A's second acquire waits the full 3 s.
    FakeClock fake;
    LoginGate::Policy policy;
    policy.maxTransientAttempts = 100;
    LoginGate gate(policy, fake.clock(), fake.wait());

    LUM_CHECK(gate.acquire("proxy-a:1080:u1") == LoginGateDecision::Proceed);
    gate.report("proxy-a:1080:u1", LoginFailure::Other);

    const auto start = fake.now();
    LUM_CHECK(gate.acquire("proxy-b:1080:u2") == LoginGateDecision::Proceed);
    LUM_CHECK_EQ(fake.now(), start);
    gate.report("proxy-b:1080:u2", LoginFailure::None);

    LUM_CHECK(gate.acquire("proxy-a:1080:u1") == LoginGateDecision::Proceed);
    LUM_CHECK(fake.now() - start >= std::chrono::seconds(3));
    gate.report("proxy-a:1080:u1", LoginFailure::None);
}

// ---------------------------------------------------------------------------
// UI source invariants
// ---------------------------------------------------------------------------

LUM_TEST(UiSources, noPanelPassesAStringBufferToImGui) {
    // The regression this exists for: panels called ImGui::InputText with a
    // std::string's data() and capacity(). ImGui writes into the buffer it is
    // given and never updates the string's size, so the text appeared on screen
    // while the string still read as empty. Every field in the bot form was
    // dead: the Create button stayed disabled and the panel said "Enter a Grow
    // ID and a password" forever, with no error anywhere to explain why.
    //
    // It is checked by reading the sources rather than by driving the widgets,
    // because the failure mode is invisible at runtime by construction. The UI
    // target is not linked into this suite and cannot be, but a grep can.
    const std::filesystem::path uiDir = std::filesystem::path(ZEPHYR_SOURCE_DIR) / "src" / "UI";
    LUM_CHECK(std::filesystem::is_directory(uiDir));

    static const char* kBad[] = {
        ".data(), ",   // and a .capacity() nearby
    };
    size_t scanned = 0;
    std::vector<std::string> offenders;

    for (const auto& entry : std::filesystem::recursive_directory_iterator(uiDir)) {
        if (entry.path().extension() != ".cpp") {
            continue;
        }
        ++scanned;
        std::ifstream file(entry.path());
        const std::string source((std::istreambuf_iterator<char>(file)),
                                 std::istreambuf_iterator<char>());
        // Look for the two halves of the mistake in the same call: a std::string
        // address and its capacity handed to one of the buffer-taking widgets.
        size_t pos = 0;
        while ((pos = source.find(".data()", pos)) != std::string::npos) {
            // The widget name comes *before* the buffer and the capacity comes
            // after it, so the window has to start well before the match.
            const size_t start = pos > 200 ? pos - 200 : 0;
            const size_t end = std::min(source.size(), pos + 200);
            const std::string window = source.substr(start, end - start);
            const bool imguiCall = window.find("InputText") != std::string::npos;
            const bool capacity = window.find(".capacity()") != std::string::npos;
            if (imguiCall && capacity) {
                offenders.push_back(entry.path().filename().string());
                break;
            }
            pos += 7;
        }
    }

    LUM_CHECK_MSG(scanned > 5, "the scan found almost no panels to check");
    for (const std::string& offender : offenders) {
        LUM_CHECK_MSG(false, offender + ": a std::string buffer is passed to an ImGui text widget");
    }
    LUM_CHECK(offenders.empty());
}

// ---------------------------------------------------------------------------
// Configuration invariants
// ---------------------------------------------------------------------------

LUM_TEST(Config, theSettingsFileHoldsTheSettingsAndNothingElse) {
    // The file beside the executable is the user's: it holds the settings, so
    // they can be found and changed by hand, and nothing that is not a
    // setting, so it cannot be used to point the app somewhere else.
    const std::string text = freshInstallConfigText();
    LUM_CHECK(text.find("\"bots\"") != std::string::npos);
    LUM_CHECK(text.find("\"max_bots\"") != std::string::npos);
    LUM_CHECK(text.find("\"logging\"") != std::string::npos);
    LUM_CHECK(text.find("\"appearance\"") != std::string::npos);
    // The app version and the licence server are not in it.
    LUM_CHECK(text.find("\"version\"") == std::string::npos);
    LUM_CHECK(text.find("\"license\"") == std::string::npos);
    LUM_CHECK(text.find("activation_url") == std::string::npos);
    LUM_CHECK(text.find("13.55.183.221") == std::string::npos);
}

LUM_TEST(License, theServerOverrideLivesInTheSecretStoreAndNotInTheSettings) {
    // A user who can edit the settings file could point the licence check at
    // a server of their own, so the endpoint is compiled in and an override
    // lives in the secret store with the envelope and the passwords.
    TempDir dir("license-server");
    SecureStorage secrets(dir.path() + "/secrets.json");

    // Nothing stored: the compiled-in default.
    LUM_CHECK_EQ(licenseServerUrl(secrets), defaultLicenseServer());

    // An override is stored in the secret store...
    LUM_CHECK(setLicenseServerUrl(secrets, "http://example.invalid").isOk());
    LUM_CHECK_EQ(licenseServerUrl(secrets), std::string("http://example.invalid"));

    // ...and the settings file never sees it.
    Config config;
    config.resetToDefaults();
    const std::string text = config.serialize();
    LUM_CHECK(text.find("example.invalid") == std::string::npos);
    LUM_CHECK(text.find("activation_url") == std::string::npos);

    // Clearing it returns the build to its own endpoint.
    LUM_CHECK(setLicenseServerUrl(secrets, "").isOk());
    LUM_CHECK_EQ(licenseServerUrl(secrets), defaultLicenseServer());
}

LUM_TEST(Config, everySchemaKeyIsReadByTheCode) {    // A configuration key that nothing reads is a setting that cannot do
    // anything: the file lists it, the user edits it, and nothing happens.
    // The schema had 28 such keys, and the file written on a fresh install
    // shipped seven of them, so the invariant is checked by reading the
    // sources rather than by driving the settings.
    //
    // The key list is read out of Config.cpp, so it follows the schema instead
    // of a copy of it, and a key that is added without a reader fails here.
    const std::filesystem::path root = std::filesystem::path(ZEPHYR_SOURCE_DIR);
    const std::filesystem::path configPath = root / "src" / "Core" / "Config.cpp";
    LUM_CHECK(std::filesystem::is_regular_file(configPath));

    std::ifstream configFile(configPath);
    const std::string configSource((std::istreambuf_iterator<char>(configFile)),
                                   std::istreambuf_iterator<char>());

    // The schema: every `section.set("key", ...)` inside a `makeX()` builder.
    // The section name is the builder's name without "make", lowercased.
    std::vector<std::string> keys;
    std::string section;
    size_t pos = 0;
    while (pos < configSource.size()) {
        const size_t lineEnd = configSource.find('\n', pos);
        const std::string line = configSource.substr(pos, lineEnd - pos);
        if (line.find("JsonValue make") != std::string::npos) {
            const size_t nameStart = line.find("make") + 4;
            const size_t nameEnd = line.find('(', nameStart);
            if (nameEnd != std::string::npos && nameEnd > nameStart) {
                section = line.substr(nameStart, nameEnd - nameStart);
                section[0] = static_cast<char>(std::tolower(section[0]));
            }
        } else if (line.find('}') != std::string::npos && !section.empty()) {
            section.clear();
        } else if (!section.empty()) {
            const size_t setAt = line.find(".set(\"");
            if (setAt != std::string::npos) {
                const size_t keyStart = setAt + 6;
                const size_t keyEnd = line.find('"', keyStart);
                if (keyEnd != std::string::npos) {
                    keys.push_back(section + "." + line.substr(keyStart, keyEnd - keyStart));
                }
            }
        }
        if (lineEnd == std::string::npos) {
            break;
        }
        pos = lineEnd + 1;
    }
    LUM_CHECK_MSG(!keys.empty(), "no configuration key was found in Config.cpp");

    // Every source file, so a reader in any layer counts.
    std::vector<std::string> sources;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root / "src")) {
        if (!entry.is_regular_file()) {
            continue;
        }
        const std::string extension = entry.path().extension().string();
        if (extension != ".cpp" && extension != ".hpp") {
            continue;
        }
        std::ifstream file(entry.path());
        sources.emplace_back((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    }
    LUM_CHECK_MSG(sources.size() > 50, "the scan found almost no sources to check");

    std::vector<std::string> dead;
    for (const std::string& key : keys) {
        // A reader is a typed accessor with the key as its first argument, or
        // the panel helper that reads a key by name. The key can sit on the
        // next line, so the window in front of it is what is searched.
        bool read = false;
        for (const std::string& source : sources) {
            size_t at = 0;
            while ((at = source.find("\"" + key + "\"", at)) != std::string::npos) {
                const size_t start = at > 60 ? at - 60 : 0;
                const std::string window = source.substr(start, at - start);
                const bool accessor = window.find("getBool(") != std::string::npos ||
                                      window.find("getInt(") != std::string::npos ||
                                      window.find("getDouble(") != std::string::npos ||
                                      window.find("getString(") != std::string::npos ||
                                      window.find("getValue(") != std::string::npos;
                const bool helper = window.find("configBool(") != std::string::npos;
                if (accessor || helper) {
                    read = true;
                    break;
                }
                // A named key can be defined in a header and read in a .cpp.
                constexpr std::string_view declaration = "constexpr char ";
                const auto constant = window.find(declaration);
                const auto end = window.find("[] = ");
                if (constant != std::string::npos && end != std::string::npos &&
                    constant + declaration.size() < end && end + 5 == window.size()) {
                    const auto name = window.substr(constant + declaration.size(),
                                                    end - constant - declaration.size());
                    for (const auto& caller : sources) {
                        for (const char* getter : {"getInt(", "getBool(", "getDouble(",
                                                   "getString(", "getValue(", "configBool("}) {
                            const auto call = getter + name;
                            if (caller.find(call + ",") != std::string::npos ||
                                caller.find(call + ")") != std::string::npos) {
                                read = true;
                                break;
                            }
                        }
                        if (read) break;
                    }
                    if (read) break;
                }
                at += key.size();
            }
            if (read) {
                break;
            }
        }
        if (!read) {
            dead.push_back(key);
        }
    }

    for (const std::string& key : dead) {
        LUM_CHECK_MSG(false, key + ": a configuration key that nothing reads");
    }
    LUM_CHECK(dead.empty());
}

int main(int argc, char** argv) {
    g_argv0 = argv[0];
    return ::zephyr::testing::run(argc, argv);
}
