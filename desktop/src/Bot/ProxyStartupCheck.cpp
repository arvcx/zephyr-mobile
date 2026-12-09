#include "Bot/ProxyStartupCheck.hpp"

namespace zephyr::bot {
ProxyStartupCheck::ProxyStartupCheck(Probe probe) : probe_(std::move(probe)) {
    if (!probe_) probe_ = [](const net::Socks5Options& options) {
        ProxyEntry entry; entry.host=options.host; entry.port=options.port; entry.user=options.username;
        return checkProxyFast(entry, options.password);
    };
}
void ProxyStartupCheck::record(const net::Socks5Options& options, const ProxyCheckOutcome& result) {
    const auto key = ProxyEntry::makeCredentialKey(options.host, options.port, options.username);
    std::lock_guard lock(mutex_);
    auto& slot = entries_[key];
    if (!slot) slot = std::make_shared<Entry>();
    ++slot->revision;
    slot->credentials = std::hash<std::string>{}(options.password);
    slot->result = result;
    slot->expires = std::chrono::steady_clock::now() +
        std::chrono::seconds(result.tcpOk && result.udpOk ? 300 : 3);
    if (entries_.size() > 256) for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        if (it->second != slot && !it->second->running) { entries_.erase(it); break; }
    }
}
ProxyCheckOutcome ProxyStartupCheck::check(const net::Socks5Options& options, bool* reused) {
    if (reused) *reused = false;
    const auto key=ProxyEntry::makeCredentialKey(options.host,options.port,options.username);
    // Cache invalidation token only; neither passwords nor this token are persisted/logged.
    const auto credentials=std::hash<std::string>{}(options.password);
    std::shared_ptr<Entry> entry;
    uint64_t revision = 0;
    {
        std::unique_lock lock(mutex_);
        auto& slot=entries_[key];
        if (!slot) slot=std::make_shared<Entry>();
        entry=slot;
        while(entry->running) entry->ready.wait(lock);
        if(entry->credentials==credentials && std::chrono::steady_clock::now()<entry->expires) {
            if (reused) *reused = true;
            return entry->result;
        }
        entry->running=true;
        revision = entry->revision;
    }
    ProxyCheckOutcome result;
    try { result=probe_(options); }
    catch (...) { result.host=options.host;result.port=options.port;result.user=options.username;result.detail="Proxy check failed"; }
    {
        std::lock_guard lock(mutex_);
        // A manual check completed while this probe ran: its newer answer wins.
        if (entry->revision == revision) {
            entry->result=result;entry->credentials=credentials;
            entry->expires=std::chrono::steady_clock::now()+std::chrono::seconds(result.tcpOk&&result.udpOk?30:3);
        } else if (entry->credentials == credentials) {
            result = entry->result;
            if (reused) *reused = true;
        }
        entry->running=false;
        entry->ready.notify_all();
        if(entries_.size()>256) for(auto it=entries_.begin();it!=entries_.end();) {
            if(it->second!=entry && !it->second->running) {it=entries_.erase(it);break;} else ++it;
        }
    }
    return result;
}
}
