#include <chrono>
#include <cstdio>
#include <string>
#include "Core/Encoding.hpp"
#include "Core/Json.hpp"
#include "Core/License.hpp"
#include "Protocol/Crypto.hpp"
using namespace zephyr;
static std::string sign(const core::LicenseData& data, const std::string& privateKey) {
    std::string payload = data.toJson();
    auto signature = crypto::signRsaSha256(payload, privateKey);
    if (signature.hasError()) return {};
    auto envelope = core::JsonValue::object();
    envelope.set("payload", core::base64Encode(payload));
    envelope.set("signature", core::base64Encode(signature.value()));
    return envelope.dump();
}
int main() {
    if (!core::LicenseManager::machineId().empty()) return 1;
    core::LicenseManager manager;
    if (manager.activate("{}").isOk()) return 2;
    if (core::LicenseManager::initializeAndroidMachineId("0000000000000000") ||
        core::LicenseManager::initializeAndroidMachineId("9774d56d682e549c") ||
        core::LicenseManager::initializeAndroidMachineId("bad")) return 3;
    if (!core::LicenseManager::initializeAndroidMachineId("1234567890abcdef")) return 4;
    const std::string id = core::LicenseManager::machineId();
    if (id.size() != 32 || !core::LicenseManager::initializeAndroidMachineId("1234567890ABCDEF") ||
        core::LicenseManager::machineId() != id || core::LicenseManager::initializeAndroidMachineId("1234567890abcdee")) return 5;
    auto keys = crypto::generateRsaKeyPair(2048);
    if (keys.hasError()) return 6;
    manager.setVerificationKey(keys.value().second);
    core::LicenseData data; data.licensee = "test"; data.edition = core::Edition::Pro; data.machineId = id; data.maxBots = 1;
    const auto valid = sign(data, keys.value().first);
    if (valid.empty() || !manager.activate(valid).isOk() || !manager.isActive() ||
        !manager.hasFeature(core::Feature::SingleBot) || !manager.allowsBotCount(1) || manager.allowsBotCount(2)) return 7;
    if (manager.activate("{}").isOk() || manager.isActive()) return 8;
    data.machineId = "wrong-machine";
    if (manager.activate(sign(data, keys.value().first)).isOk() || manager.isActive()) return 9;
    data.machineId = id;
    data.expiresAt = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count() - 60;
    if (manager.activate(sign(data, keys.value().first)).isOk() || manager.isActive()) return 10;
    std::puts("PASS scoped machine ID, signature, expiry, mismatch, bot limit, invalid replacement");
    return 0;
}
