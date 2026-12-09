#include "Core/ClientIdentityUpdater.hpp"

#include <exception>
#include <utility>

#include "Core/LicenseKeys.hpp"
#include "Core/Logger.hpp"
#include "Core/Update.hpp"
#include "Game/Net/ClientIdentityProfile.hpp"
#include "Network/HttpClient.hpp"

namespace zephyr::core {
namespace {
constexpr size_t kMaxEnvelopeBytes = 64 * 1024;
}

ClientIdentityUpdater::ClientIdentityUpdater(Config& config, std::string configPath,
                                             std::string url, Fetch fetch, std::string publicKey)
    : config_(config), configPath_(std::move(configPath)), url_(std::move(url)),
      fetch_(std::move(fetch)), publicKey_(publicKey.empty() ? keys::kManifestPublicKey : std::move(publicKey)) {}

Result<std::string> ClientIdentityUpdater::fetchRemote() const {
    if (url_.empty()) return Error(ErrorCode::UPDATE_DISABLED,"Client compatibility profile URL is not configured.");
    // A separate client carries no account, licence or game-authentication cookies.
    net::HttpClient http;
    net::HttpRequest request;
    request.url = url_;
    request.timeoutMs = 2500;
    request.followRedirects = false;
    request.headers.emplace("Accept","application/json");
    const auto response = http.perform(request);
    if (response.hasError()) return response.error();
    if (!response.value().ok())
        return Error(ErrorCode::HTTP_STATUS_ERROR,"Client compatibility profile endpoint refused the request.")
            .with("status",std::to_string(response.value().statusCode));
    if (response.value().body.size() > kMaxEnvelopeBytes)
        return Error(ErrorCode::PACKET_TOO_LARGE,"Client compatibility profile exceeds 64 KiB.");
    return response.value().body;
}

Status ClientIdentityUpdater::accept(std::string_view envelope, bool persist) {
    if (envelope.empty()) return Error(ErrorCode::UPDATE_MANIFEST_MALFORMED,"No cached client compatibility profile is available.");
    if (envelope.size() > kMaxEnvelopeBytes)
        return Error(ErrorCode::PACKET_TOO_LARGE,"Client compatibility profile exceeds 64 KiB.");
    const auto release = parseSignedRelease(envelope,publicKey_);
    if (release.hasError()) return release.error();
    if (!release.value().signatureVerified)
        return Error(ErrorCode::UPDATE_MANIFEST_SIGNATURE_INVALID,"Client compatibility profiles must carry a verified release signature.");
    const auto profile = game::parseClientIdentityProfile(release.value().clientIdentity);
    if (profile.hasError()) return profile.error();
    if (release.value().version!=profile.value().gameVersion)
        return Error(ErrorCode::UPDATE_MANIFEST_MALFORMED,"Profile version does not match its client identity.");
    if (!config_.getBool("client.auto_update",true))
        return Error(ErrorCode::UPDATE_DISABLED,"Automatic client compatibility updates were disabled during the check.");
    const auto before=game::growtopiaConstants();
    const auto adopted = game::adoptClientIdentityProfile(profile.value());
    if (!adopted.isOk()) return adopted;
    if(before.compatibilityRevision!=profile.value().revision)
        LUM_INFO("client.identity","verified profile %llu: client %s, protocol %u / redirect %u",
                 static_cast<unsigned long long>(profile.value().revision),profile.value().gameVersion.c_str(),
                 profile.value().protocol,profile.value().redirectProtocol);
    if (persist) {
        if(config_.getString("client.profile_cache",{})==envelope && !config_.dirty()) return Status::ok();
        config_.setString("client.profile_cache",std::string(envelope));
        return config_.save(configPath_);
    }
    return Status::ok();
}

void ClientIdentityUpdater::finish(const Status& result, bool network) {
    const std::lock_guard lock(mutex_);
    lastResult_ = result;
    ++generation_;
    if (network) {
        lastRefreshResult_ = result;
        ++refreshGeneration_;
        refreshCompleted_ = Clock::now();
        nextRefresh_ = refreshCompleted_ + (result.isOk() ? std::chrono::seconds(900) : std::chrono::seconds(60));
    }
    inFlight_ = false;
    owner_ = {};
    ready_.notify_all();
}

Status ClientIdentityUpdater::restore() {
    if (!config_.getBool("client.auto_update",true)) return Status::ok();
    {
        std::unique_lock lock(mutex_);
        const auto observed = generation_;
        while (inFlight_) {
            if (owner_ == std::this_thread::get_id())
                return Error(ErrorCode::UPDATE_CHECK_IN_PROGRESS,"Client compatibility check is already running on this worker.");
            ready_.wait(lock);
            if (generation_ != observed) return lastResult_;
        }
        inFlight_ = true;
        owner_ = std::this_thread::get_id();
    }
    Status result;
    try { result = accept(config_.getString("client.profile_cache",{}),false); }
    catch (const std::exception&) { result = Error(ErrorCode::UPDATE_CHECK_FAILED,"Cached client compatibility profile could not be restored."); }
    catch (...) { result = Error(ErrorCode::UPDATE_CHECK_FAILED,"Cached client compatibility profile could not be restored."); }
    finish(result,false);
    return result;
}

Status ClientIdentityUpdater::refresh(bool force) {
    // Entry time also covers callers descheduled before taking the mutex: a
    // newly completed probe must satisfy their forced request too.
    const auto requestedAt = Clock::now();
    if (!config_.getBool("client.auto_update",true)) return Status::ok();
    {
        std::unique_lock lock(mutex_);
        const auto observed = refreshGeneration_;
        while (inFlight_) {
            if (owner_ == std::this_thread::get_id())
                return Error(ErrorCode::UPDATE_CHECK_IN_PROGRESS,"Client compatibility check is already running on this worker.");
            ready_.wait(lock);
            if (refreshGeneration_ != observed) return lastRefreshResult_;
        }
        if (refreshGeneration_ != 0 && refreshCompleted_ >= requestedAt) return lastRefreshResult_;
        if (!force && Clock::now() < nextRefresh_) return lastRefreshResult_;
        // A fleet can receive update-required together. Permit one immediate
        // forced refresh, then share it rather than hitting the endpoint per bot.
        if (force && Clock::now()<nextForcedRefresh_) return lastRefreshResult_;
        if (force) nextForcedRefresh_=Clock::now()+std::chrono::seconds(30);
        inFlight_ = true;
        owner_ = std::this_thread::get_id();
    }
    Status result;
    try {
        const auto body = fetch_ ? fetch_() : fetchRemote();
        result = body.hasError() ? Status(body.error()) : accept(body.value(),true);
    } catch (const std::exception&) {
        result = Error(ErrorCode::UPDATE_CHECK_FAILED,"Client compatibility profile check failed.");
    } catch (...) {
        result = Error(ErrorCode::UPDATE_CHECK_FAILED,"Client compatibility profile check failed.");
    }
    finish(result,true);
    return result;
}

} // namespace zephyr::core
