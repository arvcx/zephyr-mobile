#pragma once

// Geo-IP country lookup for a pool entry (the proxy table's Country column).
//
// This is the only value in the pool table that comes from a third party: the
// proxy's address is sent to `api.country.is` and the answer is cached in the
// pool file. Three consequences, all deliberate:
//
//  1. **On demand, never periodic.** A lookup per entry on the health interval
//     would ship the whole pool's addresses to a third party every 15 s, for a
//     column that changes approximately never. The panel's button runs it, and
//     an entry that has a country is not looked up again.
//  2. **An empty cell is the honest state.** Every failure path returns an
//     error; nothing here writes "Unknown" or guesses a neighbour's code.
//  3. **A name is resolved first.** The service takes an address, so a proxy
//     given as a hostname would otherwise come back as a service error that
//     reads like a dead proxy.

#include <string>

#include "Core/Error.hpp"

namespace zephyr::bot {

/// Two letter ISO country code (upper case) for `host`, which may be a numeric
/// address or a name.
///
/// Blocking -- it resolves and makes an HTTPS request -- so call it from a
/// worker, never from the frame.
core::Result<std::string> lookupCountry(const std::string& host);

} // namespace zephyr::bot
