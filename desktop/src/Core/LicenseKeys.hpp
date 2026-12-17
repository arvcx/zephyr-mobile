#pragma once

// Compiled license verification material.
//
// Only the PUBLIC key lives here. The matching private key never enters the
// repository: licenses are signed by the license server in
// `~/Desktop/luminous-license-server`, which holds the private key on disk
// outside any git tree. `ZEPHYR_LICENSE_PUBLIC_KEY` overrides the compiled
// key at runtime for development.
//
// V1 is the original development key, retired: its private half was never
// distributed, so no real license can exist under it. It is kept so an
// archived license still verifies while it is being reissued.
namespace zephyr::core::keys {

inline constexpr const char* kLicensePublicKeyV1 = R"(-----BEGIN PUBLIC KEY-----
MIIBojANBgkqhkiG9w0BAQEFAAOCAY8AMIIBigKCAYEAxI0FxT6Tvp3D14kO8Swq
AFwdw4mAFqomW4m/HQinvAAq8oKpfobNNxbmPqlCoelozdhHBPCFttGdo1y7LLQT
zUtHwZYzRgJe5OBGsmJH4eiSLAdRYVFWvPSgI6SwtXXgIugY8R6aG8FhbUfpo2f5
kTj1ns3WAArcJZUPyNclt0Gse9qlzuwMNsz8pmLPeVWVkeiN23IJaYZyXmxDRebR
e0NcT1++5cuS3oXP17nEqo2GO9mkGaSHBzqP/NZW3Mn+Nr3KUwN+8/NgP/G2BDGL
LeyvlzQ9Len01VkZEpVGIaW4u35ZhwmDe5XMvFgGegoIg0p7tm/p09E4eSaXZkPq
mYcuRSViwYuH9lX7i5rkTF4phzz8JhcsfTC8PIgjMqSN0p2T+3DNq+rfE4XjabbN
YmNbT9ISPpeF/vaoHavOkHbrh/vT83YTD3Ld7Rs62vL/98K/Jk4198gdLQWfeUy7
V6NxCj6YkRQUAdHEST3JiqFE3/wOBr/MYlCh9bUHiNjBAgMBAAE=
-----END PUBLIC KEY-----)";

// The production key. The private half is at
// ~/Desktop/luminous-license-server/secrets/license_private.pem and must never
// be committed, copied into a release build, or shared.
inline constexpr const char* kLicensePublicKeyV2 = R"(-----BEGIN PUBLIC KEY-----
MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAp8Q75xVIn6a16ZQjIpSd
sdgr1hEixkangQejRl4MFi/yBhhnW1zxgp6qYlsNr/zUs/bY/IjCAMiO4ZWXRPem
gWua+TGE70wVZuPnTJ01hfEmg+5OLXcfiiP0u3WVN7BMt9Tg8Qaqd/KfsuVy86hn
7VbHsIx2teK/qaOebzIqVD33sR4RWVNrRTf5lKEQ5pWGbwYUiiM1LSKJ+8YTVKsO
c/HZPmfw6Lw+8PU5LAFrQwRG+E9FOGF+wg9VPYb7OF52Zc20cTzjehTPEgxJXGLf
TCvwo6hTDemGbteodz4V6BglUymKhuKzJEjujVrkQOe9gKwCkGYr9JhP6nKZCXFr
jQIDAQAB
-----END PUBLIC KEY-----)";

/// The release-manifest verification key. RSASSA-PKCS1-SHA256 over the
/// manifest payload; verified by UpdateChecker before an update is reported.
///
/// Today this is the same keypair as licensing (the license server holds the
/// private half outside any git tree), which means one key ceremony covers
/// both artifacts. It is a separate constant rather than an alias so it can
/// be rotated independently: mint a dedicated release key, replace this PEM,
/// and old manifests keep verifying against the licensing key without a
/// client change. `ZEPHYR_MANIFEST_PUBLIC_KEY` overrides it at runtime for
/// development, compiled out of Release exactly like the license override.
inline constexpr const char* kManifestPublicKey = kLicensePublicKeyV2;

} // namespace zephyr::core::keys
