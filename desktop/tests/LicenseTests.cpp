// License suite: the payload contract, the signature gate and the bot cap.
//
// Everything here signs with a throwaway key pair generated at runtime and
// points the manager at its public half, so the tests never depend on the
// compiled-in production key and never need the private key that lives with
// the license server. The pair is generated once per process: RSA key
// generation is slow enough that doing it per test would dominate the suite.

#include <chrono>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>
#include <string>
#include <string_view>

#include "Bot/BotManager.hpp"
#include "Core/Config.hpp"
#include "Core/Encoding.hpp"
#include "Core/Error.hpp"
#include "Core/Json.hpp"
#include "Core/License.hpp"
#include "Network/LicenseService.hpp"
#include "Network/NetworkUtils.hpp"
#include "Protocol/Crypto.hpp"
#include "TestHarness.hpp"

using namespace zephyr;

namespace {

/// A key pair plus the envelope builder built on it. Copyable view over shared
/// key material, so each test can make as many licenses as it likes.
struct TestKeys {
    std::string privateKey;
    std::string publicKey;

    static const TestKeys& instance() {
        static const TestKeys keys = [] {
            const core::Result<std::pair<std::string, std::string>> pair =
                crypto::generateRsaKeyPair(2048);
            if (pair.hasError()) {
                LUM_FAIL("could not generate a test RSA key pair: "
                         << pair.error().toString());
            }
            return TestKeys{pair.value().first, pair.value().second};
        }();
        return keys;
    }

    /// Builds a signed envelope for `data`. This is the same shape the license
    /// server emits: base64 payload, base64 signature, JSON wrapper.
    [[nodiscard]] std::string envelope(const core::LicenseData& data) const {
        const std::string payload = data.toJson();
        const core::Result<std::vector<uint8_t>> signature =
            crypto::signRsaSha256(payload, privateKey);
        if (signature.hasError()) {
            LUM_FAIL("could not sign the test license: " << signature.error().toString());
        }
        core::JsonValue wrapper = core::JsonValue::object();
        wrapper.set("payload", core::base64Encode(payload));
        wrapper.set("signature", core::base64Encode(signature.value()));
        return wrapper.dump();
    }
};

int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

core::LicenseData makeLicense(int maxBots, std::string machineId = std::string()) {
    core::LicenseData data;
    data.licensee = "tester";
    data.edition = core::Edition::Pro;
    data.issuedAt = nowSeconds();
    data.expiresAt = 0;
    data.machineId = std::move(machineId);
    data.features = {core::Feature::SingleBot, core::Feature::MultiBot, core::Feature::Automation};
    data.schemaVersion = 1;
    data.maxBots = maxBots;
    return data;
}

/// A manager that trusts the throwaway key, so a test can activate whatever it
/// just signed.
core::LicenseManager makeManager() {
    core::LicenseManager manager;
    manager.setVerificationKey(TestKeys::instance().publicKey);
    return manager;
}

} // namespace

LUM_TEST(License, maxBotsSurvivesTheJsonRoundTrip) {
    const core::Result<core::LicenseData> parsed =
        core::LicenseData::fromJson(makeLicense(37).toJson());
    LUM_CHECK(!parsed.hasError());
    LUM_CHECK_EQ(parsed.value().maxBots, 37);
    LUM_CHECK_EQ(parsed.value().licensee, std::string("tester"));
}

LUM_TEST(License, aRetiredFeatureNameDoesNotInvalidateTheLicense) {
    // The local proxy, packet inspector and MITM features were removed from the
    // client on 2026-10-21, but licenses minted before that — and server builds
    // that still list them — carry the names. Refusing the whole payload locked
    // every such customer out of an otherwise valid license. An unknown name can
    // only grant a capability this build does not have, so it is skipped.
    core::Result<core::JsonValue> parsed = core::JsonValue::parse(makeLicense(4).toJson());
    LUM_CHECK(!parsed.hasError());
    core::JsonValue payload = parsed.value();
    payload["features"].asArray().push_back(core::JsonValue(std::string("proxy")));
    payload["features"].asArray().push_back(core::JsonValue(std::string("packet_inspector")));
    payload["features"].asArray().push_back(core::JsonValue(std::string("mitm")));

    const std::string text = payload.dump();
    const core::Result<std::vector<uint8_t>> signature =
        crypto::signRsaSha256(text, TestKeys::instance().privateKey);
    LUM_CHECK(!signature.hasError());
    core::JsonValue wrapper = core::JsonValue::object();
    wrapper.set("payload", core::base64Encode(text));
    wrapper.set("signature", core::base64Encode(signature.value()));

    core::LicenseManager manager = makeManager();
    LUM_CHECK(manager.activate(wrapper.dump()).isOk());
    LUM_CHECK(manager.hasFeature(core::Feature::MultiBot));
    LUM_CHECK_EQ(manager.maxBots(), 4);
    // The three known features survive; the retired names grant nothing because
    // there is no enum value to ask about.
    LUM_CHECK_EQ(manager.data().features.size(), size_t{3});
}

LUM_TEST(License, aPayloadWithoutMaxBotsIsUnlimitedNotZeroBots) {
    // Every license issued before the field existed must keep working, and the
    // only safe reading of a missing field is unlimited: reading it as zero
    // would silently stop every old customer from running a single bot.
    std::string json = makeLicense(9).toJson();
    const size_t at = json.find("\"max_bots\":9,");
    LUM_CHECK(at != std::string::npos);
    json.erase(at, std::strlen("\"max_bots\":9,"));

    const core::Result<core::LicenseData> parsed = core::LicenseData::fromJson(json);
    LUM_CHECK(!parsed.hasError());
    LUM_CHECK_EQ(parsed.value().maxBots, 0);

    core::LicenseManager manager = makeManager();
    LUM_CHECK(manager.activate(TestKeys::instance().envelope(
                                   core::LicenseData::fromJson(json).value()))
                  .isOk());
    LUM_CHECK(manager.allowsBotCount(1000));
}

LUM_TEST(License, rejectsAnImpossibleBotCount) {
    // A negative cap or a cap past the hard ceiling is a mistake or an attack,
    // never a real order. Refusing the whole payload is better than clamping it,
    // because a clamp would hide the difference between 4 bots and a typo.
    // The JSON is written by hand: toJson() omits a non-positive cap, so going
    // through the serialiser could not produce these payloads at all.
    const auto payloadWith = [](std::string_view cap) {
        return std::string("{\"edition\":\"pro\",\"issued_at\":1,\"max_bots\":") +
               std::string(cap) + ",\"schema\":1}";
    };

    // A string or a boolean must not become a bot count: getInt() would turn
    // them into 0 or 1, and 0 is unlimited.
    for (const std::string_view cap : {"-1", "10001", "99999999999999999999", "1e400", "\"x\"",
                                       "true", "1.5", "[]", "{}"}) {
        LUM_CHECK(core::LicenseData::fromJson(payloadWith(cap)).hasError());
    }
    for (const std::string_view cap : {"0", "1", "4", "10000"}) {
        LUM_CHECK(!core::LicenseData::fromJson(payloadWith(cap)).hasError());
    }
}

LUM_TEST(License, allowsBotCountHonoursTheCapAndUnlimited) {
    core::LicenseManager manager = makeManager();
    LUM_CHECK(!manager.isActive());
    // An inactive manager must not block anything: the UI gate is what stops an
    // unlicensed app, and refusing bots here as well would just hide the reason.
    LUM_CHECK(manager.allowsBotCount(500));

    LUM_CHECK(manager.activate(TestKeys::instance().envelope(makeLicense(3))).isOk());
    LUM_CHECK_EQ(manager.maxBots(), 3);
    LUM_CHECK(manager.allowsBotCount(0));
    LUM_CHECK(manager.allowsBotCount(3));
    LUM_CHECK(!manager.allowsBotCount(4));

    LUM_CHECK(manager.activate(TestKeys::instance().envelope(makeLicense(0))).isOk());
    LUM_CHECK(manager.allowsBotCount(100000));
}

LUM_TEST(License, activationRejectsATamperedPayload) {
    core::LicenseManager manager = makeManager();
    const std::string envelope = TestKeys::instance().envelope(makeLicense(3));

    // The realistic attack: swap the base64 payload for one that says 30 bots
    // and leave the signature alone. If this passes, the scheme is decorative.
    const size_t at = envelope.find(core::base64Encode(makeLicense(3).toJson()));
    LUM_CHECK(at != std::string::npos);
    std::string tampered = envelope;
    tampered.replace(at, core::base64Encode(makeLicense(3).toJson()).size(),
                     core::base64Encode(makeLicense(30).toJson()));

    const core::Status status = manager.activate(tampered);
    LUM_CHECK(!status.isOk());
    LUM_CHECK(!manager.isActive());
    LUM_CHECK_EQ(static_cast<int>(manager.lastError().code()),
                 static_cast<int>(core::ErrorCode::LICENSE_INVALID_SIGNATURE));
}

LUM_TEST(License, activationRejectsAnEnvelopeSignedByAnotherKey) {
    core::LicenseManager manager = makeManager();
    const core::Result<std::pair<std::string, std::string>> other =
        crypto::generateRsaKeyPair(2048);
    LUM_CHECK(!other.hasError());

    const TestKeys attacker{other.value().first, other.value().second};
    const core::Status status = manager.activate(attacker.envelope(makeLicense(64)));
    LUM_CHECK(!status.isOk());
    LUM_CHECK(!manager.isActive());
}

LUM_TEST(License, aLicenseBoundElsewhereIsRefused) {
    core::LicenseManager manager = makeManager();
    const core::Status status =
        manager.activate(TestKeys::instance().envelope(makeLicense(3, "some-other-pc")));
    LUM_CHECK(!status.isOk());
    LUM_CHECK(!manager.isActive());
    LUM_CHECK_EQ(static_cast<int>(manager.status()),
                 static_cast<int>(core::LicenseStatus::MachineMismatch));
}

LUM_TEST(License, aLicenseBoundToThisMachineIsAccepted) {
    core::LicenseManager manager = makeManager();
    const core::Status status = manager.activate(
        TestKeys::instance().envelope(makeLicense(3, core::LicenseManager::machineId())));
    LUM_CHECK(status.isOk());
    LUM_CHECK(manager.isActive());
}

LUM_TEST(License, anExpiredLicenseIsRefusedEvenWithAValidSignature) {
    core::LicenseData data = makeLicense(3);
    data.expiresAt = nowSeconds() - 60;
    core::LicenseManager manager = makeManager();
    const core::Status status = manager.activate(TestKeys::instance().envelope(data));
    LUM_CHECK(!status.isOk());
    LUM_CHECK(!manager.isActive());
}

LUM_TEST(License, aMalformedEnvelopeIsRefusedWithoutCrashing) {
    core::LicenseManager manager = makeManager();
    for (const char* junk : {"", "{}", "not json", "{\"payload\":123}", "[]",
                             "{\"payload\":\"###\",\"signature\":\"###\"}"}) {
        const core::Status status = manager.activate(junk);
        LUM_CHECK(!status.isOk());
        LUM_CHECK(!manager.isActive());
    }
}

LUM_TEST(License, serviceReportsNoStoredLicenseOnAFreshMachine) {
    // SecureStorage needs a real root, so this uses a directory that belongs to
    // the test run. An empty store must report honestly rather than throw.
    const std::string root = std::filesystem::temp_directory_path().string() +
                             "/zephyr-license-tests-empty";
    std::filesystem::remove_all(root);

    core::SecureStorage storage(root + "/secrets.json");
    net::HttpClient http;
    core::LicenseManager manager;
    net::LicenseService service(manager, storage, http, "http://127.0.0.1:8787");

    const net::LicenseState state = service.restoreStored();
    LUM_CHECK(!state.active);
    LUM_CHECK(!manager.isActive());
    std::filesystem::remove_all(root);
}

LUM_TEST(License, serviceStoresWhatTheServerSignedAndSignsOutAgain) {
    // The whole point of the store: an envelope the server produced survives a
    // restart and verifies offline, with no server running at all.
    const std::string root = std::filesystem::temp_directory_path().string() +
                             "/zephyr-license-tests-store";
    std::filesystem::remove_all(root);

    const std::string envelope = TestKeys::instance().envelope(makeLicense(4));

    core::SecureStorage storage(root + "/secrets.json");
    net::HttpClient http;

    {
        core::LicenseManager manager = makeManager();
        net::LicenseService service(manager, storage, http, "http://127.0.0.1:8787");
        LUM_CHECK(service.restoreStored().active == false);

        // Stand in for the HTTP exchange: this is the exact envelope the server
        // would have returned.
        LUM_CHECK(manager.activate(envelope).isOk());
        LUM_CHECK(storage.store("license.envelope", envelope).isOk());
    }

    {
        // Fresh manager, so nothing can be carried over in memory.
        core::LicenseManager manager = makeManager();
        net::LicenseService service(manager, storage, http, "http://127.0.0.1:8787");
        const net::LicenseState state = service.restoreStored();
        LUM_CHECK(state.active);
        LUM_CHECK_EQ(state.maxBots, 4);
        LUM_CHECK_EQ(state.licensee, std::string("tester"));

        service.signOut();
        LUM_CHECK(!manager.isActive());
        LUM_CHECK(!service.restoreStored().active);
    }

    std::filesystem::remove_all(root);
}

LUM_TEST(License, botManagerRefusesToCreateBeyondThePaidCap) {
    const std::string root = std::filesystem::temp_directory_path().string() +
                             "/zephyr-license-tests-bots";
    std::filesystem::remove_all(root);

    core::Config config;
    // A generous config cap: the license has to be the one that stops them,
    // because raising a number in a text file must never raise what was paid for.
    config.setInt("bots.max_bots", 64);

    core::LicenseManager manager = makeManager();
    LUM_CHECK(manager.activate(TestKeys::instance().envelope(makeLicense(2))).isOk());

    const game::ItemDatabase emptyItems;
    bot::BotManager bots(nullptr, &config, &emptyItems);
    bots.setLicense(&manager);

    bot::BotConfig first;
    first.name = "one";
    LUM_CHECK(!bots.create(first).hasError());
    bot::BotConfig second;
    second.name = "two";
    LUM_CHECK(!bots.create(second).hasError());
    LUM_CHECK_EQ(bots.count(), size_t{2});

    bot::BotConfig third;
    third.name = "three";
    const core::Result<uint32_t> refused = bots.create(third);
    LUM_CHECK(refused.hasError());
    LUM_CHECK_EQ(static_cast<int>(refused.error().code()),
                 static_cast<int>(core::ErrorCode::LICENSE_BOT_LIMIT_EXCEEDED));
    LUM_CHECK_EQ(bots.count(), size_t{2});

    // Freeing a slot frees the cap, so removing a bot is always allowed.
    LUM_CHECK(bots.remove(bots.all().front()->id()).isOk());
    LUM_CHECK(!bots.create(third).hasError());
    LUM_CHECK_EQ(bots.count(), size_t{2});

    std::filesystem::remove_all(root);
}

LUM_TEST(License, botManagerKeepsTheStricterOfTheTwoCaps) {
    core::Config config;
    config.setInt("bots.max_bots", 1);

    core::LicenseManager manager = makeManager();
    LUM_CHECK(manager.activate(TestKeys::instance().envelope(makeLicense(8))).isOk());

    const game::ItemDatabase emptyItems;
    bot::BotManager bots(nullptr, &config, &emptyItems);
    bots.setLicense(&manager);

    bot::BotConfig first;
    first.name = "one";
    LUM_CHECK(!bots.create(first).hasError());

    bot::BotConfig second;
    second.name = "two";
    const core::Result<uint32_t> refused = bots.create(second);
    LUM_CHECK(refused.hasError());
    // The config cap was the binding one, so the user gets the config error
    // rather than being told to buy a license they already paid for.
    LUM_CHECK_EQ(static_cast<int>(refused.error().code()),
                 static_cast<int>(core::ErrorCode::PROXY_LIMIT_EXCEEDED));
}

LUM_TEST(License, anUnlimitedLicenseDoesNotRemoveTheConfigCap) {
    core::Config config;
    config.setInt("bots.max_bots", 2);

    core::LicenseManager manager = makeManager();
    LUM_CHECK(manager.activate(TestKeys::instance().envelope(makeLicense(0))).isOk());

    const game::ItemDatabase emptyItems;
    bot::BotManager bots(nullptr, &config, &emptyItems);
    bots.setLicense(&manager);

    for (int index = 0; index < 2; ++index) {
        bot::BotConfig cfg;
        cfg.name = "bot-" + std::to_string(index);
        LUM_CHECK(!bots.create(cfg).hasError());
    }
    bot::BotConfig third;
    third.name = "bot-3";
    LUM_CHECK(bots.create(third).hasError());
    LUM_CHECK_EQ(bots.count(), size_t{2});
}

LUM_TEST(License, machineIdIsStableAndOpaque) {
    // Stable across calls, or every heartbeat would look like a new machine and
    // every session would be rejected.
    const std::string first = core::LicenseManager::machineId();
    const std::string second = core::LicenseManager::machineId();
    LUM_CHECK(!first.empty());
    LUM_CHECK_EQ(first, second);

    // 32 hex characters. Fixed width and alphabet are what make it comparable in
    // a support thread without the user having to read it aloud.
    LUM_CHECK_EQ(first.size(), size_t{32});
    for (const char c : first) {
        LUM_CHECK((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                  (c >= 'A' && c <= 'F'));
    }

    // Not the raw material. /etc/machine-id and the DMI uuid must never appear
    // in the value that is sent to the server.
    LUM_CHECK(first.find("machine-id") == std::string::npos);
    LUM_CHECK(first.find("dmi") == std::string::npos);
    // Neither the salt nor the product name it predates: the salt is named
    // after the product's old name on purpose (see kMachineIdSalt), so a check
    // against one spelling would quietly stop testing anything.
    LUM_CHECK(first.find("machineid") == std::string::npos);
    LUM_CHECK(first.find("zephyr") == std::string::npos);
    LUM_CHECK(first.find("sylphie") == std::string::npos);
}

LUM_TEST(License, aBoundLicenseOnlyVerifiesOnItsOwnMachine) {
    // The payload check is what makes a copied envelope useless elsewhere, so it
    // is worth pinning: an envelope bound to a different machine must be
    // rejected rather than quietly accepted.
    const std::string envelopeForThisMachine =
        TestKeys::instance().envelope(makeLicense(4, core::LicenseManager::machineId()));
    const std::string envelopeForAnother =
        TestKeys::instance().envelope(makeLicense(4, std::string(32, '0')));

    core::LicenseManager here = makeManager();
    LUM_CHECK(here.activate(envelopeForThisMachine).isOk());
    LUM_CHECK(here.isActive());

    core::LicenseManager elsewhere = makeManager();
    LUM_CHECK(!elsewhere.activate(envelopeForAnother).isOk());
    LUM_CHECK(!elsewhere.isActive());
    LUM_CHECK(elsewhere.status() == core::LicenseStatus::MachineMismatch);
}

LUM_TEST(License, anUnboundLicenseIsPortable) {
    // An empty machine id in the payload means the user paid for a license that
    // is not tied to hardware. Refusing it would break a legitimate purchase, so
    // the check has to skip rather than compare against an empty fingerprint.
    const std::string portable = TestKeys::instance().envelope(makeLicense(4));
    core::LicenseManager manager = makeManager();
    LUM_CHECK(manager.activate(portable).isOk());
    LUM_CHECK(manager.isActive());
}

/// The base URL the fake server is listening on.
/// A minimal HTTP responder that answers activate and heartbeat.
///
/// A real loopback server rather than a stubbed HttpClient: `perform` is not
/// virtual, and making it virtual only so a test could replace it would be the
/// wrong trade. A real socket also means the test covers the request the client
/// actually sends, including the cookie jar added earlier.
class FakeLicenseServer {
public:
    enum class Mode : uint8_t { Accept, Refuse, NetworkDown };

    void start() {
        socket_ = std::make_unique<net::TcpSocket>();
        if (!socket_->listen("127.0.0.1", 0, 8).isOk()) {
            return;
        }
        port_ = socket_->localPort();
        running_ = true;
        thread_ = std::thread([this] { loop(); });
    }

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

    ~FakeLicenseServer() { stop(); }

    void activateWith(Mode mode, std::string reason = "revoked") {
        std::lock_guard lock(mutex_);
        activateMode_ = mode;
        reason_ = std::move(reason);
    }
    void heartbeatWith(Mode mode, std::string reason = "revoked") {
        std::lock_guard lock(mutex_);
        heartbeatMode_ = mode;
        reason_ = std::move(reason);
    }
    /// The allowance the server reports, so a client that adopts the heartbeat's
    /// envelope can be seen to have taken the new value.
    void heartbeatMaxBots(int maxBots) {
        std::lock_guard lock(mutex_);
        heartbeatMaxBots_ = maxBots;
    }
    [[nodiscard]] int heartbeatCalls() const {
        std::lock_guard lock(mutex_);
        return heartbeatCalls_;
    }
    [[nodiscard]] std::string activationTarget() const {
        std::lock_guard lock(mutex_);
        return activationTarget_;
    }
    [[nodiscard]] uint16_t port() const { return port_; }
    /// A URL nothing is listening on, for the "server is down" case.
    static std::string unreachableUrl() {
        const core::Result<uint16_t> port = net::findFreePort("127.0.0.1");
        if (port.hasError()) {
            LUM_FAIL("could not find a free port: " << port.error().toString());
        }
        return "http://127.0.0.1:" + std::to_string(port.value());
    }

private:
    void loop() {
        while (running_) {
            net::Result<net::TcpSocketPtr> accepted = socket_->accept();
            if (accepted.hasError() || !accepted.value()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            std::unique_ptr<net::TcpSocket> client = std::move(accepted.value());
            std::string head;
            std::array<uint8_t, 4096> buffer{};
            while (head.find("\r\n\r\n") == std::string::npos) {
                const net::Result<size_t> read = client->receiveBlocking(buffer, 2000);
                if (read.hasError() || read.value() == 0) {
                    break;
                }
                head.append(reinterpret_cast<const char*>(buffer.data()), read.value());
            }
            respond(*client, head);
            client->close();
        }
    }

    void respond(net::TcpSocket& client, const std::string& head) {
        const bool isHeartbeat = head.find("/v1/heartbeat") != std::string::npos;
        Mode mode = Mode::Accept;
        std::string reason;
        int maxBots = 4;
        {
            const std::lock_guard lock(mutex_);
            if (isHeartbeat) {
                ++heartbeatCalls_;
                mode = heartbeatMode_;
                maxBots = heartbeatMaxBots_;
            } else {
                mode = activateMode_;
                const size_t firstSpace = head.find(' ');
                if (firstSpace != std::string::npos) {
                    const size_t targetStart = firstSpace + 1;
                    activationTarget_ = head.substr(targetStart, head.find(' ', targetStart) - targetStart);
                }
            }
            reason = reason_;
        }

        // NetworkDown is modelled by closing without a reply, which is what the
        // client sees from a server that went away mid-request.
        if (mode == Mode::NetworkDown) {
            return;
        }
        core::JsonValue body = core::JsonValue::object();
        int status = 200;
        if (mode == Mode::Refuse) {
            status = 409;
            body.set("ok", false);
            body.set("reason", reason);
            body.set("message", "refused");
        } else {
            body.set("ok", true);
            // A signed envelope, not just a payload: the client verifies it
            // offline and a payload alone would be refused, which is exactly the
            // property that makes the server untrusted and worth testing.
            core::JsonValue envelope = core::JsonValue::object();
            auto data = makeLicense(isHeartbeat ? maxBots : 4);
            if (isHeartbeat) {
                data.clientSettings = {"2.1.0", "https://discord.gg/update", "https://example.com/hub"};
            }
            const std::string payload = data.toJson();
            envelope.set("payload", core::base64Encode(payload));
            const core::Result<std::vector<uint8_t>> signature = crypto::signRsaSha256(
                payload, TestKeys::instance().privateKey);
            if (signature.hasError()) {
                return;
            }
            envelope.set("signature", core::base64Encode(signature.value()));
            body.set("envelope", std::move(envelope));
            core::JsonValue license = core::JsonValue::object();
            license.set("licensee", "tester");
            license.set("edition", "premium");
            license.set("max_bots", static_cast<int64_t>(isHeartbeat ? maxBots : 4));
            license.set("expires_at", static_cast<int64_t>(0));
            body.set("license", std::move(license));
            if (isHeartbeat) {
                body.set("next_in_seconds", static_cast<int64_t>(600));
                body.set("online", true);
            }
        }
        const std::string text = body.dump();
        const std::string response = "HTTP/1.1 " + std::to_string(status) +
                                     " X\r\nContent-Type: application/json\r\nContent-Length: " +
                                     std::to_string(text.size()) +
                                     "\r\nConnection: close\r\n\r\n" + text;
        static_cast<void>(client.sendBlocking(
            std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(response.data()),
                                     response.size()),
            2000));
    }

    std::unique_ptr<net::TcpSocket> socket_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    uint16_t port_ = 0;
    mutable std::mutex mutex_;
    Mode activateMode_ = Mode::Accept;
    Mode heartbeatMode_ = Mode::Accept;
    std::string reason_ = "revoked";
    std::string activationTarget_;
    int heartbeatMaxBots_ = 4;
    int heartbeatCalls_ = 0;
};

std::string serverUrl(const FakeLicenseServer& server) {
    return "http://127.0.0.1:" + std::to_string(server.port());
}

LUM_TEST(License, discordApprovalWaitsForSignedEnvelope) {
    FakeLicenseServer server;
    server.activateWith(FakeLicenseServer::Mode::Refuse, "approval_pending");
    server.start();
    net::HttpClient http;
    const auto file = std::filesystem::temp_directory_path() / "zephyr-test-discord-approval.json";
    std::filesystem::remove(file);
    core::SecureStorage storage(file.string());
    core::LicenseManager manager;
    manager.setVerificationKey(TestKeys::instance().publicKey);
    net::LicenseService service(manager, storage, http, serverUrl(server));
    constexpr std::string_view code = "LUM-TEST-TEST-TEST";

    const auto pending = service.signIn(code);
    LUM_CHECK(!pending.active && pending.reason == "approval_pending");
    LUM_CHECK(!service.hasLapsedStoredCode());
    LUM_CHECK_EQ(server.activationTarget(), "/v1/activate?discord_approval=request");

    server.activateWith(FakeLicenseServer::Mode::Refuse, "approval_denied");
    const auto denied = service.signIn(code, true);
    LUM_CHECK(!denied.active && denied.reason == "approval_denied");
    LUM_CHECK_EQ(server.activationTarget(), "/v1/activate?discord_approval=poll");

    server.activateWith(FakeLicenseServer::Mode::Accept);
    LUM_CHECK(service.signIn(code, true).active);
    LUM_CHECK(service.describeActive().active);
    service.signOut();
    std::filesystem::remove(file);
}

LUM_TEST(License, heartbeatAdoptsTheServersBotAllowance) {
    // The point of re-issuing the envelope every heartbeat: a user who bought
    // more bots has to get them without signing in again.
    const std::string root = std::filesystem::temp_directory_path().string() +
                             "/zephyr-license-hb-allowance";
    std::filesystem::remove_all(root);

    FakeLicenseServer server;
    server.start();
    net::HttpClient http;
    core::SecureStorage storage(root + "/secrets.json");
    core::LicenseManager manager;
    manager.setVerificationKey(TestKeys::instance().publicKey);
    net::LicenseService service(manager, storage, http, serverUrl(server));

    const net::LicenseState signedIn = service.signIn("LUM-TEST-TEST-TEST");
    LUM_CHECK(signedIn.active);
    LUM_CHECK_EQ(manager.maxBots(), 4);
    LUM_CHECK(manager.clientSettings().latestVersion.empty());

    server.heartbeatMaxBots(12);
    const net::LicenseState beat = service.heartbeat();
    LUM_CHECK(beat.active);
    LUM_CHECK_EQ(manager.maxBots(), 12);
    LUM_CHECK_EQ(manager.clientSettings().latestVersion, std::string("2.1.0"));
    LUM_CHECK_EQ(manager.clientSettings().discordUrl, std::string("https://discord.gg/update"));
    LUM_CHECK_EQ(manager.clientSettings().hubUrl, std::string("https://example.com/hub"));
    LUM_CHECK_EQ(beat.nextHeartbeatSeconds, uint32_t{600});
    LUM_CHECK(!beat.offlineGrace);
    LUM_CHECK_EQ(server.heartbeatCalls(), 1);

    std::filesystem::remove_all(root);
}

LUM_TEST(License, aRefusedHeartbeatStopsTheLicense) {
    // Without this, a revoked license keeps working until the envelope the app
    // already holds would have expired, which is the whole gap the heartbeat
    // exists to close.
    const std::string root = std::filesystem::temp_directory_path().string() +
                             "/zephyr-license-hb-refused";
    std::filesystem::remove_all(root);

    FakeLicenseServer server;
    server.start();
    net::HttpClient http;
    core::SecureStorage storage(root + "/secrets.json");
    core::LicenseManager manager;
    manager.setVerificationKey(TestKeys::instance().publicKey);
    net::LicenseService service(manager, storage, http, serverUrl(server));

    LUM_CHECK(service.signIn("LUM-TEST-TEST-TEST").active);
    server.heartbeatWith(FakeLicenseServer::Mode::Refuse, "revoked");

    const net::LicenseState beat = service.heartbeat();
    LUM_CHECK(!beat.active);
    // The reason is the server's own token, not a fixed string: "revoked" and
    // "expired" call for different things to be said to the user, and the answer
    // already arrives on the wire.
    LUM_CHECK_EQ(beat.reason, std::string("revoked"));
    LUM_CHECK(!manager.isActive());

    // And the stored envelope is gone, so a restart cannot restore it.
    LUM_CHECK(storage.load(net::LicenseService::kStorageKey).hasError());
    std::filesystem::remove_all(root);
}

LUM_TEST(License, anUnreachableServerKeepsTheLicenseForAWhile) {
    // The asymmetry that matters: refusing a paying user because their proxy
    // blinked is worse than the revocation delay it would buy. The envelope was
    // verified locally and nothing has invalidated it.
    const std::string root = std::filesystem::temp_directory_path().string() +
                             "/zephyr-license-hb-offline";
    std::filesystem::remove_all(root);

    FakeLicenseServer server;
    server.start();
    net::HttpClient http;
    core::SecureStorage storage(root + "/secrets.json");
    core::LicenseManager manager;
    manager.setVerificationKey(TestKeys::instance().publicKey);
    net::LicenseService service(manager, storage, http, serverUrl(server));

    LUM_CHECK(service.signIn("LUM-TEST-TEST-TEST").active);
    server.heartbeatWith(FakeLicenseServer::Mode::NetworkDown);

    const net::LicenseState beat = service.heartbeat();
    LUM_CHECK(beat.active);
    // The flag is the whole answer: the license is fine, the server is not
    // reachable, and the UI says exactly that rather than showing a refusal.
    LUM_CHECK(beat.offlineGrace);
    LUM_CHECK(beat.message.empty());
    LUM_CHECK(beat.reason.empty());
    LUM_CHECK(manager.isActive());
    // And it asks again on the client's own cadence rather than giving up.
    LUM_CHECK_EQ(beat.nextHeartbeatSeconds, uint32_t{net::LicenseService::kHeartbeatSeconds});

    std::filesystem::remove_all(root);
}

LUM_TEST(License, aLicenseWithNoStoredCodeCannotHeartbeat) {
    // A pasted envelope has no code to quote back, so there is nothing to ask
    // about. That is a limitation and is reported as such, not as a failure.
    const std::string root = std::filesystem::temp_directory_path().string() +
                             "/zephyr-license-hb-nocode";
    std::filesystem::remove_all(root);

    FakeLicenseServer server;
    server.start();
    net::HttpClient http;
    core::SecureStorage storage(root + "/secrets.json");
    core::LicenseManager manager;
    const std::string envelope = TestKeys::instance().envelope(makeLicense(3));
    manager.setVerificationKey(TestKeys::instance().publicKey);
    net::LicenseService service(manager, storage, http, serverUrl(server));

    LUM_CHECK(service.activateEnvelope(envelope, true).active);
    const net::LicenseState beat = service.heartbeat();
    LUM_CHECK(beat.active);
    LUM_CHECK_EQ(server.heartbeatCalls(), 0);
    std::filesystem::remove_all(root);
}

LUM_TEST(License, theCodeIsRestoredSoARestartCanStillHeartbeat) {
    // Without the code coming back from storage, a restart would verify the
    // cached envelope and then never ask the server anything again, which is
    // exactly the window in which a revoke would go unnoticed.
    const std::string root = std::filesystem::temp_directory_path().string() +
                             "/zephyr-license-hb-restore";
    std::filesystem::remove_all(root);

    FakeLicenseServer server;
    server.start();
    net::HttpClient http;
    core::SecureStorage storage(root + "/secrets.json");
    core::LicenseManager manager;
    manager.setVerificationKey(TestKeys::instance().publicKey);
    net::LicenseService service(manager, storage, http, serverUrl(server));

    LUM_CHECK(service.signIn("LUM-TEST-TEST-TEST").active);
    // Stored beside the envelope, so a restart has something to quote back.
    LUM_CHECK_EQ(storage.load(net::LicenseService::kCodeStorageKey).value(),
                 std::string("LUM-TEST-TEST-TEST"));

    {
        // A fresh service over the same storage, which is what a restart is.
        core::LicenseManager restored;
        restored.setVerificationKey(TestKeys::instance().publicKey);
        net::LicenseService afterRestart(restored, storage, http, serverUrl(server));
        LUM_CHECK(afterRestart.restoreStored().active);
        LUM_CHECK(afterRestart.heartbeat().active);
    }
    LUM_CHECK_EQ(server.heartbeatCalls(), 1);

    std::filesystem::remove_all(root);
}

LUM_TEST(License, aHeartbeatWithoutARestoreStillAsksTheServer) {
    // Application::maybeHeartbeatLicense builds one service per beat and only
    // heartbeat() runs on it; restoreStored ran on whoever restored the
    // license at startup. That is the case the previous test cannot see: a
    // fresh instance, an already-active manager, no restore first. Without a
    // storage read here every beat after a relaunch silently sends nothing and
    // reports the license active -- the exact window a revocation exploits.
    const std::string root = std::filesystem::temp_directory_path().string() +
                             "/zephyr-license-hb-fresh";
    std::filesystem::remove_all(root);

    FakeLicenseServer server;
    server.start();
    net::HttpClient http;
    core::SecureStorage storage(root + "/secrets.json");
    core::LicenseManager manager;
    manager.setVerificationKey(TestKeys::instance().publicKey);
    net::LicenseService activating(manager, storage, http, serverUrl(server));
    LUM_CHECK(activating.signIn("LUM-TEST-TEST-TEST").active);
    LUM_CHECK_EQ(server.heartbeatCalls(), 0);

    {
        // The beat's own instance, exactly what the frame loop constructs.
        net::LicenseService beat(manager, storage, http, serverUrl(server));
        const net::LicenseState state = beat.heartbeat();
        LUM_CHECK(state.active);
        LUM_CHECK_EQ(state.nextHeartbeatSeconds, uint32_t{600});
    }
    LUM_CHECK_EQ(server.heartbeatCalls(), 1);

    std::filesystem::remove_all(root);
}

LUM_TEST_MAIN()
