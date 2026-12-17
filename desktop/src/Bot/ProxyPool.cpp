#include "Bot/ProxyPool.hpp"
#include "Bot/ProxyHealth.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <sstream>

#include "Core/Logger.hpp"

namespace zephyr::bot {

using core::Error;
using core::ErrorCode;
using core::Result;
using core::Status;

constexpr const char* kSubsystem = "bot.proxypool";

const char* toString(ProxyAssignment mode) noexcept {
    switch (mode) {
    case ProxyAssignment::Sticky: return "sticky";
    case ProxyAssignment::RoundRobin: return "round-robin";
    }
    return "sticky";
}

Result<ProxyAssignment> proxyAssignmentFromString(std::string_view value) {
    if (value == "sticky") {
        return ProxyAssignment::Sticky;
    }
    if (value == "round-robin" || value == "roundrobin") {
        return ProxyAssignment::RoundRobin;
    }
    return Error(ErrorCode::INVALID_ARGUMENT, "unknown proxy assignment mode: " + std::string(value))
        .with("expected", "sticky, round-robin");
}

std::string ProxyEntry::makeCredentialKey(const std::string& host, uint16_t port,
                                          const std::string& user) {
    // Not hashed: this is a key, not a secret, and an operator reading
    // SecureStorage needs to be able to tell which entry a stored password
    // belongs to. The host is lowercased because DNS names are case insensitive
    // and `Proxy.example` and `proxy.example` are one proxy.
    std::string key = "proxy.pool.";
    for (const char c : host) {
        key.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    key += '.';
    key += std::to_string(port);
    key += '.';
    key += user;
    return key;
}

std::string ProxyEntry::describe() const {
    std::string out = host + ':' + std::to_string(port);
    if (!user.empty()) {
        out += ':' + user;
    }
    return out;
}


Result<size_t> ProxyPool::importText(std::string_view text,
                                      std::vector<std::pair<std::string, std::string>>* passwords) {
    std::istringstream stream{std::string(text)};
    std::string line;
    size_t added = 0;
    size_t parsed = 0;
    size_t lineNumber = 0;
    std::vector<std::string> rejected;

    while (std::getline(stream, line)) {
        ++lineNumber;
        // Strip a trailing CR so a file authored on Windows imports cleanly; it
        // is the kind of thing that makes every line look malformed.
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const size_t first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line[first] == '#') {
            continue;
        }
        const size_t last = line.find_last_not_of(" \t");
        line = line.substr(first, last - first + 1);

        // Accept common SOCKS5 URLs as well as pool-file host:port lines.
        if (line.rfind("socks5://", 0) == 0) {
            line.erase(0, 9);
            const size_t at = line.rfind('@');
            if (at != std::string::npos) {
                const std::string credentials = line.substr(0, at);
                const size_t separator = credentials.find(':');
                if (separator == std::string::npos) {
                    rejected.push_back(std::to_string(lineNumber));
                    continue;
                }
                line = line.substr(at + 1) + ':' + credentials.substr(0, separator) +
                       ':' + credentials.substr(separator + 1);
            }
        }

        // host:port[:user[:password]] - the last field is optional because most
        // pool files carry only what a proxy with no auth needs.
        std::vector<std::string> fields;
        size_t start = 0;
        while (true) {
            const size_t colon = line.find(':', start);
            if (colon == std::string::npos) {
                fields.push_back(line.substr(start));
                break;
            }
            fields.push_back(line.substr(start, colon - start));
            start = colon + 1;
            if (fields.size() == 4) {
                // A fifth colon and everything after it belongs to the password,
                // which may legitimately contain one.
                fields.back() += ':' + line.substr(start);
                break;
            }
        }

        if (fields.size() < 2 || fields[0].empty()) {
            rejected.push_back(std::to_string(lineNumber));
            continue;
        }
        char* portEnd = nullptr;
        const long port = std::strtol(fields[1].c_str(), &portEnd, 10);
        if (port <= 0 || port > 65535 || portEnd == fields[1].c_str() || *portEnd != '\0') {
            rejected.push_back(std::to_string(lineNumber));
            continue;
        }
        ++parsed;

        ProxyEntry entry;
        entry.host = fields[0];
        entry.port = static_cast<uint16_t>(port);
        entry.user = fields.size() > 2 ? fields[2] : std::string();
        entry.credentialKey =
            entry.user.empty() ? std::string() : ProxyEntry::makeCredentialKey(entry.host, entry.port, entry.user);
        if (add(std::move(entry))) {
            ++added;
        }
        if (fields.size() > 3 && !fields[3].empty() && passwords != nullptr) {
            const std::string key =
                ProxyEntry::makeCredentialKey(fields[0], static_cast<uint16_t>(port), fields[2]);
            passwords->emplace_back(key, fields[3]);
        }
    }

    if (!rejected.empty()) {
        std::string where;
        for (const std::string& number : rejected) {
            if (!where.empty()) {
                where += ", ";
            }
            where += number;
        }
        // A partial import is a result, not a failure: the lines that did parse
        // are useful and the caller needs to know which did not.
        LUM_WARN(kSubsystem, "proxy pool: skipped malformed line(s) %s of %s", where.c_str(),
                 std::to_string(lineNumber).c_str());
    }
    if (parsed == 0 && !rejected.empty()) {
        return Error(ErrorCode::INVALID_ARGUMENT, "Invalid proxy format; use host:port:user:password or socks5://user:password@host:port");
    }
    LUM_INFO(kSubsystem, "proxy pool: imported %zu entr%s", added,
             added == 1 ? "y" : "ies");
    return added;
}

bool ProxyPool::add(ProxyEntry entry) {
    if (!entry.valid()) {
        return false;
    }
    std::lock_guard lock(mutex_);
    for (ProxyEntry& existing : entries_) {
        if (existing.host == entry.host && existing.port == entry.port && existing.user == entry.user) {
            // Replace rather than append: a re-import of a corrected file should
            // not leave the broken line in the pool forever.
            entry.udpCapable = entry.udpCapable || existing.udpCapable;
            entry.latencyMs = entry.latencyMs != 0 ? entry.latencyMs : existing.latencyMs;
            existing = std::move(entry);
            return false;
        }
    }
    entries_.push_back(std::move(entry));
    return true;
}

void ProxyPool::remove(const std::string& host, uint16_t port, const std::string& user) {
    std::lock_guard lock(mutex_);
    const auto found = std::find_if(entries_.begin(), entries_.end(), [&](const ProxyEntry& entry) {
        return entry.host == host && entry.port == port && entry.user == user;
    });
    if (found == entries_.end()) return;
    const size_t removed = static_cast<size_t>(found - entries_.begin());
    entries_.erase(found);
    std::erase_if(assignments_, [&](const auto& assignment) { return assignment.second == removed; });
    for (auto& assignment : assignments_) {
        if (assignment.second > removed) --assignment.second;
    }
}

size_t ProxyPool::size() const {
    std::lock_guard lock(mutex_);
    return entries_.size();
}

std::vector<ProxyEntry> ProxyPool::entries() const {
    std::lock_guard lock(mutex_);
    return entries_;
}

std::vector<ProxyEntry> ProxyPool::udpCapable() const {
    std::lock_guard lock(mutex_);
    std::vector<ProxyEntry> usable;
    for (const ProxyEntry& entry : entries_) {
        if (!entry.probed || entry.udpCapable) {
            usable.push_back(entry);
        }
    }
    return usable;
}

Result<ProxyEntry> ProxyPool::assign(uint32_t botId, ProxyAssignment mode,
                                    std::span<const std::string> configuredEndpoints) {
    std::lock_guard lock(mutex_);
    if (entries_.empty()) {
        // Not a failure for the caller to handle per bot: "no pool configured"
        // means every bot runs direct, and BotManager decides that once rather
        // than treating it as an error twenty times.
        return Error(ErrorCode::INVALID_ARGUMENT, "the proxy pool is empty");
    }

    // A bot that already has one keeps it. Re-assigning on every reconnect is
    // what invalidates the server's session for that address.
    for (const auto& [assignedId, index] : assignments_) {
        if (assignedId == botId && index < entries_.size()) {
            return entries_[index];
        }
    }

    // Prefer something that has not just failed. A proxy that is down should be
    // skipped rather than handed out again on the next bot.
    const size_t total = entries_.size();
    bool hasReachable = false;
    for (size_t attempt = 0; attempt < total; ++attempt) {
        const size_t index = mode == ProxyAssignment::Sticky ? attempt : (cursor_ + attempt) % total;
        const ProxyEntry& entry = entries_[index];
        const auto now=std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        const bool retryQuick=entry.quickChecked && entry.lastCheckUnix>0 && now-entry.lastCheckUnix>=30;
        if (entry.isDown() && !retryQuick) continue;
        hasReachable = true;
        const std::string endpoint = ProxyEntry::makeCredentialKey(entry.host, entry.port, "");
        const auto reserved = std::count_if(assignments_.begin(), assignments_.end(),
            [&](const auto& assignment) {
                const ProxyEntry& used = entries_[assignment.second];
                return ProxyEntry::makeCredentialKey(used.host, used.port, "") == endpoint;
            });
        const auto configured = std::count(configuredEndpoints.begin(), configuredEndpoints.end(), endpoint);
        if (std::max(reserved, configured) >= botsPerProxy_) continue;

        if (mode == ProxyAssignment::RoundRobin) {
            cursor_ = static_cast<uint32_t>((index + 1) % total);
        }
        assignments_.emplace_back(botId, index);
        return entry;
    }

    return hasReachable
        ? Error(ErrorCode::PROXY_LIMIT_EXCEEDED, "All usable proxies are full")
              .with("bots_per_proxy", std::to_string(botsPerProxy_))
        : Error(ErrorCode::PROXY_UNREACHABLE, "every proxy in the pool has failed repeatedly")
              .with("pool_size", std::to_string(total));
}

Result<ProxyEntry> ProxyPool::assignedTo(uint32_t botId) const {
    std::lock_guard lock(mutex_);
    for (const auto& [assignedId, index] : assignments_) {
        if (assignedId == botId) {
            if (index < entries_.size()) {
                return entries_[index];
            }
            return Error(ErrorCode::INVALID_ARGUMENT, "the assigned proxy is no longer in the pool");
        }
    }
    return Error(ErrorCode::INVALID_ARGUMENT, "this bot has no proxy from the pool");
}

void ProxyPool::release(uint32_t botId) {
    std::lock_guard lock(mutex_);
    assignments_.erase(std::remove_if(assignments_.begin(), assignments_.end(),
                                      [&](const auto& pair) { return pair.first == botId; }),
                       assignments_.end());
}

Result<ProxyEntry> ProxyPool::reserve(uint32_t botId, const std::string& host, uint16_t port,
                                      const std::string& user) {
    std::lock_guard lock(mutex_);
    const auto already = std::find_if(assignments_.begin(), assignments_.end(),
                                      [botId](const auto& pair) { return pair.first == botId; });
    if (already != assignments_.end()) {
        if (already->second < entries_.size()) {
            return entries_[already->second];
        }
        assignments_.erase(already);
    }
    const auto found = std::find_if(entries_.begin(), entries_.end(),
                                    [&](const ProxyEntry& entry) {
                                        return entry.host == host && entry.port == port &&
                                               entry.user == user;
                                    });
    if (found == entries_.end()) {
        return Error(ErrorCode::INVALID_ARGUMENT, "the saved proxy is no longer in the pool")
            .with("proxy", ProxyEntry::makeCredentialKey(host, port, user));
    }
    assignments_.emplace_back(botId, static_cast<size_t>(found - entries_.begin()));
    return *found;
}

void ProxyPool::recordQuickCheck(const ProxyCheckOutcome& outcome) {
    std::lock_guard lock(mutex_);
    for(auto& entry:entries_) if(entry.host==outcome.host && entry.port==outcome.port && entry.user==outcome.user) {
        entry.probed=true;entry.quickChecked=true;entry.tcpOk=outcome.tcpOk;entry.udpCapable=outcome.udpOk;
        entry.httpOk=false;entry.gtReachableNow=false;entry.gtProbed=false;entry.gtReachable=false;
        entry.latencyMs=outcome.latencyMs;
        entry.lastCheckUnix=std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        entry.consecutiveFailures=outcome.tcpOk&&outcome.udpOk?0:std::max(2u,entry.consecutiveFailures);
        return;
    }
}

void ProxyPool::noteProbe(const std::string& host, uint16_t port, bool udpCapable,
                          uint32_t latencyMs) {
    std::lock_guard lock(mutex_);
    for (ProxyEntry& entry : entries_) {
        if (entry.host == host && entry.port == port) {
            entry.probed = true;
            entry.udpCapable = udpCapable;
            entry.latencyMs = latencyMs;
            return;
        }
    }
}

void ProxyPool::noteFailure(const std::string& host, uint16_t port) {
    std::lock_guard lock(mutex_);
    for (ProxyEntry& entry : entries_) {
        if (entry.host == host && entry.port == port) {
            ++entry.consecutiveFailures;
            return;
        }
    }
}

void ProxyPool::recordCheck(const std::string& host, uint16_t port, const std::string& user,
                            bool tcpOk, bool udpOk,
                            uint32_t latencyMs, int64_t unixSeconds, bool httpOk, bool gtOk) {
    std::lock_guard lock(mutex_);
    for (ProxyEntry& entry : entries_) {
        if (entry.host == host && entry.port == port && entry.user == user) {
            entry.probed = true;
            entry.tcpOk = tcpOk;
            entry.udpCapable = udpOk;
            entry.httpOk = httpOk;
            entry.gtReachableNow = gtOk;
            if (!tcpOk || !udpOk || !gtOk) {
                entry.gtReachable = false;
                entry.gtProbed = false;
            }
            entry.quickChecked = false;
            entry.lastCheckUnix = unixSeconds;
            if (tcpOk) {
                // It answered, so it is not down. A TCP-only proxy is incapable,
                // not dead, and the columns say which.
                entry.consecutiveFailures = 0;
                entry.latencyMs = latencyMs;
            } else {
                ++entry.consecutiveFailures;
            }
            return;
        }
    }
}

void ProxyPool::recordGtProbe(const std::string& host, uint16_t port,
                              const std::string& user, bool reachable) {
    std::lock_guard lock(mutex_);
    for (ProxyEntry& entry : entries_) {
        if (entry.host == host && entry.port == port && entry.user == user) {
            entry.gtReachable = reachable;
            entry.gtProbed = true;
            return;
        }
    }
}


void ProxyPool::recordCountry(const std::string& host, uint16_t port, const std::string& code) {
    if (code.empty()) {
        // A failed lookup must not clear a country that is already known: the
        // cell would go blank on a transient DNS or service hiccup.
        return;
    }
    std::lock_guard lock(mutex_);
    for (ProxyEntry& entry : entries_) {
        if (entry.host == host && entry.port == port) {
            entry.country = code;
            return;
        }
    }
}

Result<ProxyEntry> ProxyPool::find(const std::string& host, uint16_t port) const {
    std::lock_guard lock(mutex_);
    for (const ProxyEntry& entry : entries_) {
        if (entry.host == host && entry.port == port) {
            return entry;
        }
    }
    return Error(ErrorCode::INVALID_ARGUMENT, "no such proxy in the pool").with("entry",
                                                                               host + ":" +
                                                                                   std::to_string(port));
}

void ProxyPool::setBotsPerProxy(int limit) {
    std::lock_guard lock(mutex_);
    botsPerProxy_ = std::clamp(limit, 1, kMaxBotsPerProxy);
}

int ProxyPool::botsPerProxy() const {
    std::lock_guard lock(mutex_);
    return botsPerProxy_;
}

core::JsonValue ProxyPool::toJson() const {
    std::lock_guard lock(mutex_);
    core::JsonValue list = core::JsonValue::array();
    for (const ProxyEntry& entry : entries_) {
        core::JsonValue item = core::JsonValue::object();
        item.set("host", entry.host);
        item.set("port", static_cast<int64_t>(entry.port));
        if (!entry.user.empty()) {
            item.set("user", entry.user);
            // The key, not the password. This file is the one most likely to be
            // copied around, so it holds no credential material.
            item.set("credential_key", entry.credentialKey);
        }
        if (!entry.country.empty()) {
            // Cached, so the address goes to the geo service once and not on
            // every start (Bot/ProxyGeo.hpp).
            item.set("country", entry.country);
        }
        list.push(std::move(item));
    }
    core::JsonValue root = core::JsonValue::object();
    root.set("mode", std::string(toString(mode_)));
    root.set("bots_per_proxy", static_cast<int64_t>(botsPerProxy_));
    root.set("entries", std::move(list));
    return root;
}

core::Status ProxyPool::loadFromJson(const core::JsonValue& value) {
    ProxyAssignment mode = mode_;
    if (const core::JsonValue& parsed = value["mode"]; parsed.isString()) {
        const auto chosen = proxyAssignmentFromString(parsed.asString());
        if (chosen.hasError()) {
            return chosen.error();
        }
        mode = chosen.value();
    }

    const int64_t limit = std::clamp<int64_t>(
        value.getInt("bots_per_proxy", kDefaultBotsPerProxy), 1, kMaxBotsPerProxy);

    std::vector<ProxyEntry> loaded;
    if (const core::JsonValue& entries = value["entries"]; entries.isArray()) {
        for (const core::JsonValue& item : entries.asArray()) {
            ProxyEntry entry;
            entry.host = item.getString("host", "");
            entry.port = static_cast<uint16_t>(item.getInt("port", 0));
            entry.user = item.getString("user", "");
            entry.credentialKey = item.getString("credential_key", "");
            // Absent in a pool file written before the country column existed,
            // which is not a problem: it just stays empty until a lookup runs.
            entry.country = item.getString("country", "");
            if (entry.valid()) {
                loaded.push_back(std::move(entry));
            }
        }
    }
    // Replaced wholesale, and only once the new contents are known good: a
    // half-loaded pool would hand bots addresses the user just deleted.
    {
        std::lock_guard lock(mutex_);
        entries_ = std::move(loaded);
        assignments_.clear();
        cursor_ = 0;
        mode_ = mode;
        botsPerProxy_ = static_cast<int>(limit);
    }
    return Status::ok();
}

} // namespace zephyr::bot
