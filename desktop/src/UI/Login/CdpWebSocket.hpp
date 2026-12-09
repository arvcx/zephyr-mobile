#pragma once

// A WebSocket client exactly big enough for the Chrome DevTools Protocol over
// loopback, which is how the Google sign-in talks to the Chromium it spawned
// when there is no WebView2 Runtime. RFC 6455, and only the parts CDP needs:
// one masked text frame out, text messages in, ping answered with pong, close
// honoured. No compression, no binary payloads, no extensions: CDP is JSON
// text, and the messages it sends back are single frames in practice, but
// continuation frames are assembled anyway because a JSON reply of an
// unassembled half would read as a protocol error rather than a slow one.
//
// The frame codec is public so the tests can pin it without a browser on the
// other end of the socket.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "Core/Error.hpp"
#include "Network/Socket.hpp"
#include "Network/TcpSocket.hpp"

namespace zephyr::ui::cdp {

/// One decoded frame. `final` is the FIN bit; a text message split across
/// frames arrives here as opcode 1 then opcode 0 continuations.
struct WsFrame {
    bool final = false;
    uint8_t opcode = 0;
    std::string payload;
};

class CdpWebSocket {
public:
    ~CdpWebSocket();
    CdpWebSocket(const CdpWebSocket&) = delete;
    CdpWebSocket& operator=(const CdpWebSocket&) = delete;

    /// TCP connect plus the HTTP Upgrade handshake. `ws://` only: the debug
    /// port is loopback, so there is no TLS to speak of here.
    static core::Result<std::unique_ptr<CdpWebSocket>> connect(std::string_view wsUrl, int timeoutMs);

    [[nodiscard]] bool isOpen() const { return socket_ != nullptr; }

    /// One masked text frame carrying the JSON payload. Masking is not
    /// optional: a client frame that is not masked is a protocol violation the
    /// peer is allowed to drop.
    core::Result<size_t> sendText(std::string_view payload);

    /// One complete text message. Control frames are answered or dropped here,
    /// so the caller only ever sees payloads.
    core::Result<std::string> receiveText(int timeoutMs);

    void close();

    /// The codec, public for the tests. Client side: FIN + text + mask.
    static std::vector<uint8_t> frameText(std::string_view payload);
    /// Server side: unmasked by the RFC, but a masked frame is unmasked too --
    /// the codec is the same code either way, and the tests feed it what
    /// frameText produced.
    static core::Result<WsFrame> parseServerFrame(const uint8_t* data, size_t size, size_t* consumed);

private:
    CdpWebSocket() = default;
    explicit CdpWebSocket(std::unique_ptr<net::TcpSocket> socket);

    core::Result<size_t> sendFrame(uint8_t opcode, std::string_view payload);

    std::unique_ptr<net::TcpSocket> socket_;
    std::vector<uint8_t> pending_;
};

} // namespace zephyr::ui::cdp
