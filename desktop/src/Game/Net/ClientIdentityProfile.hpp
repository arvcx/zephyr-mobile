#pragma once
#include "Game/Net/GrowtopiaLogin.hpp"

namespace zephyr::game {
struct ClientIdentityProfile {
    uint64_t revision = 0;
    uint32_t protocol = 0, redirectProtocol = 0;
    std::string gameVersion;
    std::vector<std::pair<std::string,std::string>> greetingFields;
};
Result<ClientIdentityProfile> parseClientIdentityProfile(const JsonValue& value);
core::Status applyClientIdentityProfile(GrowtopiaConstants& constants,const ClientIdentityProfile& profile);
/// Merge into the shared identity atomically; sessions already in progress keep their snapshot.
core::Status adoptClientIdentityProfile(const ClientIdentityProfile& profile);
bool adoptDiscoveredGameVersion(std::string_view version);
}
