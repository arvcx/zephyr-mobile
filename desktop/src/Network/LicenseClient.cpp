#include "Network/LicenseClient.hpp"

#include "Core/Json.hpp"
#include "Core/Logger.hpp"

namespace zephyr::net {

namespace {

constexpr const char* kSubsystem = "net.license";

std::string joinUrl(std::string_view base, std::string_view path) {
    std::string url(base);
    while (!url.empty() && url.back() == '/') {
        url.pop_back();
    }
    url.append(path);
    return url;
}

/// The server answers with {ok:false, reason, message} on refusal. Both are
/// needed: the reason drives the icon, the message is what the user reads.
///
/// The reason always rides along in the context (`with("reason", ...)`); the
/// code only picks the friendliest bucket it can. Unknown reasons — "unknown"
/// for a code the store has never heard of, "banned", "rate_limited" — deliberately
/// keep LICENSE_SERVER_UNREACHABLE as the *code*, because there is no narrower
/// one, but the reason string is what callers are meant to read, and
/// LicenseService::refusalReason() does.
core::Error serverRefusal(std::string_view reason, std::string_view message) {
    core::ErrorCode code = core::ErrorCode::LICENSE_SERVER_UNREACHABLE;
    if (reason == "format") {
        code = core::ErrorCode::LICENSE_MALFORMED;
    } else if (reason == "revoked" || reason == "expired") {
        code = core::ErrorCode::LICENSE_EXPIRED;
    } else if (reason == "machine") {
        code = core::ErrorCode::LICENSE_MACHINE_MISMATCH;
    }
    return core::Error(code, message.empty() ? std::string("the license server refused this code")
                                              : std::string(message))
        .with("reason", std::string(reason));
}

} // namespace

LicenseClient::LicenseClient(std::string baseUrl, HttpClient& http)
    : baseUrl_(std::move(baseUrl)), http_(http) {}

void LicenseClient::setBaseUrl(std::string baseUrl) {
    baseUrl_ = std::move(baseUrl);
}

Result<HttpResponse> LicenseClient::postJson(std::string url, std::string body, uint32_t timeoutMs) {
    HttpRequest request;
    request.method = HttpRequest::Method::Post;
    request.url = std::move(url);
    request.body = std::move(body);
    request.contentType = "application/json";
    request.timeoutMs = timeoutMs;
    request.followRedirects = followRedirects_;
    return http_.perform(request);
}

Result<ActivationResponse> LicenseClient::activate(std::string_view code, std::string_view machineId,
                                                   std::string_view clientVersion, uint32_t timeoutMs,
                                                   bool pollApproval) {
    core::JsonValue body = core::JsonValue::object();
    body.set("code", std::string(code));
    body.set("machine_id", std::string(machineId));
    body.set("client", std::string(clientVersion));

    const std::string_view path = pollApproval ? "/v1/activate?discord_approval=poll"
                                               : "/v1/activate?discord_approval=request";
    Result<HttpResponse> response = postJson(joinUrl(baseUrl_, path), body.dump(0), timeoutMs);
    if (response.hasError()) {
        LUM_WARN(kSubsystem, "activate failed: %s", response.error().toString().c_str());
        return core::Error(core::ErrorCode::LICENSE_SERVER_UNREACHABLE,
                     "could not reach the license server")
            .with("url", baseUrl_)
            .with("cause", response.error().toString());
    }

    const HttpResponse& httpResponse = response.value();
    Result<core::JsonValue> parsed = core::JsonValue::parse(httpResponse.body);
    if (parsed.hasError()) {
        return core::Error(core::ErrorCode::HTTP_PARSE_ERROR, "license server sent a malformed reply");
    }
    const core::JsonValue& root = parsed.value();

    if (!httpResponse.ok() || !root.getBool("ok", false)) {
        return serverRefusal(root.getString("reason", ""), root.getString("message", ""));
    }

    const core::JsonValue& envelope = root["envelope"];
    if (!envelope.isObject()) {
        return core::Error(core::ErrorCode::HTTP_PARSE_ERROR, "license server sent no envelope");
    }

    ActivationResponse out;
    out.envelope = envelope.dump(0);
    out.firstActivation = root.getBool("first_activation", false);

    const core::JsonValue& license = root["license"];
    out.summary.licensee = license.getString("licensee", "");
    out.summary.edition = license.getString("edition", "");
    out.summary.maxBots = static_cast<int>(license.getInt("max_bots", 0));
    out.summary.expiresAt = license.getInt("expires_at", 0);

    LUM_INFO(kSubsystem, "license activated for '%s' (%d bot(s))", out.summary.licensee.c_str(),
             out.summary.maxBots);
    return out;
}

Result<HeartbeatResponse> LicenseClient::heartbeat(std::string_view code, std::string_view machineId,
                                                   std::string_view clientVersion,
                                                   uint32_t timeoutMs) {
    core::JsonValue body = core::JsonValue::object();
    body.set("code", std::string(code));
    body.set("machine_id", std::string(machineId));
    body.set("client", std::string(clientVersion));
    // The version travels with every heartbeat so an owner asking "which build
    // is this customer on" can answer without asking the customer.
    body.set("version", std::string(clientVersion));

    Result<HttpResponse> response =
        postJson(joinUrl(baseUrl_, "/v1/heartbeat"), body.dump(0), timeoutMs);
    if (response.hasError()) {
        // A network failure is deliberately not a refusal: the caller must be
        // able to tell "the server is unreachable" from "the license was
        // revoked", because only the second one should stop the bots.
        return core::Error(core::ErrorCode::LICENSE_SERVER_UNREACHABLE,
                     "could not reach the license server")
            .with("url", baseUrl_)
            .with("cause", response.error().toString());
    }

    const HttpResponse& httpResponse = response.value();
    Result<core::JsonValue> parsed = core::JsonValue::parse(httpResponse.body);
    if (parsed.hasError()) {
        return core::Error(core::ErrorCode::HTTP_PARSE_ERROR,
                     "license server sent a malformed heartbeat reply");
    }
    const core::JsonValue& root = parsed.value();

    if (!httpResponse.ok() || !root.getBool("ok", false)) {
        return serverRefusal(root.getString("reason", ""), root.getString("message", ""));
    }

    const core::JsonValue& envelope = root["envelope"];
    if (!envelope.isObject()) {
        return core::Error(core::ErrorCode::HTTP_PARSE_ERROR,
                     "the heartbeat reply carried no envelope");
    }

    HeartbeatResponse out;
    out.envelope = envelope.dump(0);
    // Follow the server's cadence rather than assuming one, and keep the existing
    // default when the field is missing so an older server is still usable.
    const int64_t next = root.getInt("next_in_seconds", 300);
    out.nextInSeconds = next > 0 ? static_cast<uint32_t>(next) : 300u;
    out.online = root.getBool("online", false);

    const core::JsonValue& license = root["license"];
    out.summary.licensee = license.getString("licensee", "");
    out.summary.edition = license.getString("edition", "");
    out.summary.maxBots = static_cast<int>(license.getInt("max_bots", 0));
    out.summary.expiresAt = license.getInt("expires_at", 0);

    return out;
}

Result<ExtendResponse> LicenseClient::extend(std::string_view code, std::string_view machineId,
                                             std::string_view extendKey, uint32_t timeoutMs) {
    core::JsonValue body = core::JsonValue::object();
    body.set("code", std::string(code));
    body.set("machine_id", std::string(machineId));
    body.set("extend_key", std::string(extendKey));

    Result<HttpResponse> response =
        postJson(joinUrl(baseUrl_, "/v1/extend"), body.dump(0), timeoutMs);
    if (response.hasError()) {
        return core::Error(core::ErrorCode::LICENSE_SERVER_UNREACHABLE,
                     "could not reach the license server")
            .with("url", baseUrl_)
            .with("cause", response.error().toString());
    }

    const HttpResponse& httpResponse = response.value();
    Result<core::JsonValue> parsed = core::JsonValue::parse(httpResponse.body);
    if (parsed.hasError()) {
        return core::Error(core::ErrorCode::HTTP_PARSE_ERROR, "license server sent a malformed reply");
    }
    const core::JsonValue& root = parsed.value();

    if (!httpResponse.ok() || !root.getBool("ok", false)) {
        return serverRefusal(root.getString("reason", ""), root.getString("message", ""));
    }

    const core::JsonValue& envelope = root["envelope"];
    if (!envelope.isObject()) {
        return core::Error(core::ErrorCode::HTTP_PARSE_ERROR, "license server sent no envelope");
    }

    ExtendResponse out;
    out.envelope = envelope.dump(0);
    out.daysAdded = static_cast<int>(root.getInt("days_added", 0));

    const core::JsonValue& license = root["license"];
    out.summary.licensee = license.getString("licensee", "");
    out.summary.edition = license.getString("edition", "");
    out.summary.maxBots = static_cast<int>(license.getInt("max_bots", 0));
    out.summary.expiresAt = license.getInt("expires_at", 0);

    LUM_INFO(kSubsystem, "license extended by %d day(s)", out.daysAdded);
    return out;
}

Result<std::string> LicenseClient::health(uint32_t timeoutMs) {
    Result<HttpResponse> response = http_.get(joinUrl(baseUrl_, "/v1/health"), timeoutMs);
    if (response.hasError()) {
        return core::Error(core::ErrorCode::LICENSE_SERVER_UNREACHABLE, "license server is unreachable")
            .with("cause", response.error().toString());
    }
    if (!response.value().ok()) {
        return core::Error(core::ErrorCode::HTTP_STATUS_ERROR,
                     "license server answered with status " + std::to_string(response.value().statusCode));
    }
    Result<core::JsonValue> parsed = core::JsonValue::parse(response.value().body);
    if (parsed.hasError() || !parsed.value().getBool("ok", false)) {
        return core::Error(core::ErrorCode::HTTP_PARSE_ERROR, "license server sent a malformed reply");
    }
    return parsed.value().getString("service", "luminous-license-server");
}

} // namespace zephyr::net
