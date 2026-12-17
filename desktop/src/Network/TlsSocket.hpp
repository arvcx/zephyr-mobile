#pragma once

// TLS transport built on OpenSSL, layered over TcpSocket.
//
// Used for the app's own HTTPS traffic: the dashboard and login handshake, and
// the license server. Callers can narrow CA/hostname verification further with
// an SPKI pin; pinning never replaces certificate-chain verification.

#include <memory>
#include <string>
#include <vector>

#include "Core/Error.hpp"
#include "Network/Socket.hpp"
#include "Network/TcpSocket.hpp"

namespace zephyr::net {

struct TlsOptions {
    bool verifyPeer = true;
    bool verifyHost = true;
    std::string serverName;      ///< SNI; defaults to the endpoint host
    std::string caFile;          ///< exclusive CA-bundle override
    bool allowSelfSigned = false;
    /// SPKI SHA-256 fingerprints this connection is allowed to present, as
    /// lowercase hex with no separators. Empty means "no pinning": chain and host
    /// verification still apply. See TlsSocket::setPinnedKeys for why that is the
    /// right shape (PRD2 L-05).
    std::vector<std::string> pinnedSpki;
};

class TlsSocket final : public Socket {
public:
    TlsSocket() = default;
    ~TlsSocket() override;

    TlsSocket(const TlsSocket&) = delete;
    TlsSocket& operator=(const TlsSocket&) = delete;

    /// Performs TCP connect and the TLS handshake synchronously. Call from a
    /// network thread; the UI never calls this directly.
    Status connect(const Endpoint& endpoint, const SocketOptions& options = {}) override;
    void close() override;

    Result<size_t> send(std::span<const uint8_t> data) override;
    Result<size_t> receive(std::span<uint8_t> buffer) override;

    /// Writes everything, retrying WANT_READ/WANT_WRITE until the timeout.
    Result<size_t> sendBlocking(std::span<const uint8_t> data, int timeoutMs) override;

    /// Waits for plaintext; WANT_READ/WANT_WRITE are retried until the
    /// timeout so a busy read loop never spins.
    Result<size_t> receiveBlocking(std::span<uint8_t> buffer, int timeoutMs) override;

    [[nodiscard]] bool readable() const override;
    [[nodiscard]] bool writable() const override;
    [[nodiscard]] SocketState state() const override { return state_; }
    [[nodiscard]] bool connected() const override {
        return state_ == SocketState::Connected && tcp_ && tcp_->connected();
    }
    [[nodiscard]] NativeSocket nativeHandle() const override {
        return tcp_ ? tcp_->nativeHandle() : kInvalidSocket;
    }
    [[nodiscard]] std::string peerDescription() const override {
        return tcp_ ? tcp_->peerDescription() : "disconnected";
    }
    [[nodiscard]] std::string lastError() const override { return lastError_; }

    void setOptions(const TlsOptions& options) { tlsOptions_ = options; }
    [[nodiscard]] const TlsOptions& options() const noexcept { return tlsOptions_; }

    /// Subject and issuer of the negotiated certificate (for the proxy UI).
    [[nodiscard]] std::string peerCertificateSubject() const;
    [[nodiscard]] std::string cipherName() const;

    /// The SPKI SHA-256 fingerprint of the negotiated certificate, lowercase hex.
    /// This is what a pin is matched against, and it is exposed so a user can be
    /// told what to paste into the config.
    [[nodiscard]] std::string peerSpkiSha256() const;
    /// Adds a fingerprint to the pin set. Colons, spaces and upper case are
    /// normalised away, because a user pasting from `openssl s_client` output
    /// brings all three. Returns an error for anything that is not 64 hex
    /// characters, rather than storing a pin that can never match.
    core::Status pinSpkiSha256(std::string fingerprint);
    [[nodiscard]] std::vector<std::string> pinnedSpki() const { return tlsOptions_.pinnedSpki; }
    /// True when this connection is pinned. Unpinned is not the same as
    /// unverified: chain and host verification always run.
    [[nodiscard]] bool pinning() const noexcept { return !tlsOptions_.pinnedSpki.empty(); }

    /// The underlying TCP socket, for the reactor and for byte counters.
    [[nodiscard]] TcpSocket& tcp() { return *tcp_; }
    [[nodiscard]] TcpSocket* tcpPtr() { return tcp_.get(); }

    /// Adopts an existing TCP connection that is already pointed at a TLS peer.
    Status adopt(std::unique_ptr<TcpSocket> socket, const TlsOptions& options);

private:
    Status handshake();
    /// Checks the negotiated key against the pin set. A no-op when unpinned:
    /// pinning narrows what is accepted, it never replaces chain verification,
    /// which has already run by the time this is called.
    Status verifyPinnedKey();

    std::unique_ptr<TcpSocket> tcp_;
    void* ssl_ = nullptr;      ///< SSL*
    void* context_ = nullptr;  ///< SSL_CTX*
    SocketState state_ = SocketState::Closed;
    TlsOptions tlsOptions_{};
    std::string lastError_;
    bool handshakeDone_ = false;
    std::vector<uint8_t> plaintext_;
};

} // namespace zephyr::net
