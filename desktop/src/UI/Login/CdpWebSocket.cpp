#include "UI/Login/CdpWebSocket.hpp"

#include <array>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "Core/Encoding.hpp"
#include "Network/HttpClient.hpp"

namespace zephyr::ui::cdp {

namespace {

constexpr size_t kMaxFrameBytes = 16u * 1024u * 1024u; ///< a CDP reply larger than this is not a reply

std::vector<uint8_t> maskBytes() {
    std::random_device device;
    return {static_cast<uint8_t>(device()), static_cast<uint8_t>(device()),
            static_cast<uint8_t>(device()), static_cast<uint8_t>(device())};
}

/// Writes `payload` as one masked client frame of the given opcode.
std::vector<uint8_t> frameWith(uint8_t opcode, std::string_view payload) {
    std::vector<uint8_t> frame;
    frame.push_back(static_cast<uint8_t>(0x80 | opcode)); // FIN | opcode
    const size_t length = payload.size();
    const std::vector<uint8_t> mask = maskBytes();
    if (length <= 125) {
        frame.push_back(static_cast<uint8_t>(0x80 | length));
    } else if (length <= 0xFFFF) {
        frame.push_back(static_cast<uint8_t>(0x80 | 126));
        frame.push_back(static_cast<uint8_t>((length >> 8) & 0xFF));
        frame.push_back(static_cast<uint8_t>(length & 0xFF));
    } else {
        frame.push_back(static_cast<uint8_t>(0x80 | 127));
        for (int shift = 56; shift >= 0; shift -= 8) {
            frame.push_back(static_cast<uint8_t>((length >> shift) & 0xFF));
        }
    }
    frame.insert(frame.end(), mask.begin(), mask.end());
    for (size_t i = 0; i < length; ++i) {
        frame.push_back(static_cast<uint8_t>(payload[i]) ^ mask[i % 4]);
    }
    return frame;
}

} // namespace

CdpWebSocket::CdpWebSocket(std::unique_ptr<net::TcpSocket> socket) : socket_(std::move(socket)) {}

CdpWebSocket::~CdpWebSocket() {
    close();
}

core::Result<std::unique_ptr<CdpWebSocket>> CdpWebSocket::connect(std::string_view wsUrl, int timeoutMs) {
    const core::Result<net::ParsedUrl> parsed = net::parseUrl(std::string(wsUrl), 80);
    if (parsed.hasError()) {
        return parsed.error();
    }
    const net::Endpoint endpoint{parsed.value().host,
                                 static_cast<uint16_t>(parsed.value().port != 0 ? parsed.value().port : 80)};

    const core::Result<std::vector<net::ResolvedAddress>> addresses = net::resolve(endpoint.host, endpoint.port);
    if (addresses.hasError()) {
        return addresses.error();
    }
    std::unique_ptr<net::TcpSocket> socket;
    for (const net::ResolvedAddress& address : addresses.value()) {
        core::Result<std::unique_ptr<net::TcpSocket>> created = net::TcpSocket::create();
        if (created.hasError()) {
            continue;
        }
        const core::Status connected = (*created)->connectBlocking(net::Endpoint{address.address, endpoint.port});
        if (connected.isOk()) {
            socket = std::move(created.value());
            break;
        }
    }
    if (socket == nullptr) {
        return core::Error(core::ErrorCode::SOCKET_CONNECT_FAILED, "no debug port address answered");
    }

    // The upgrade request. The key is random bytes, base64, exactly as the RFC
    // asks; Chrome answers 101 or closes, and anything else is not a CDP
    // endpoint.
    const std::vector<uint8_t> raw = maskBytes();
    const std::string key = core::base64Encode(std::span<const uint8_t>(raw.data(), raw.size()));
    std::string request = "GET " + parsed.value().path + " HTTP/1.1\r\n";
    request += "Host: " + parsed.value().host + "\r\n";
    request += "Upgrade: websocket\r\n";
    request += "Connection: Upgrade\r\n";
    request += "Sec-WebSocket-Key: " + key + "\r\n";
    request += "Sec-WebSocket-Version: 13\r\n\r\n";

    const core::Result<size_t> sent = socket->sendBlocking(
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(request.data()), request.size()), timeoutMs);
    if (sent.hasError() || sent.value() != request.size()) {
        return core::Error(core::ErrorCode::SOCKET_CONNECT_FAILED,
                           "the debug port did not take the upgrade request");
    }

    std::string reply;
    reply.reserve(256);
    std::vector<uint8_t> buffer(4096);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (reply.find("\r\n\r\n") == std::string::npos) {
        if (std::chrono::steady_clock::now() > deadline) {
            return core::Error(core::ErrorCode::SOCKET_TIMEOUT, "the debug port never answered the upgrade");
        }
        const core::Result<size_t> read = socket->receiveBlocking(buffer, timeoutMs);
        if (read.hasError()) {
            return read.error();
        }
        if (read.value() == 0) {
            return core::Error(core::ErrorCode::SOCKET_CLOSED, "the debug port closed during the upgrade");
        }
        reply.append(reinterpret_cast<const char*>(buffer.data()), read.value());
    }
    if (reply.find(" 101 ") == std::string::npos) {
        return core::Error(core::ErrorCode::SOCKET_CONNECT_FAILED, "the debug port refused the upgrade");
    }

    return std::unique_ptr<CdpWebSocket>(new CdpWebSocket(std::move(socket)));
}

core::Result<size_t> CdpWebSocket::sendText(std::string_view payload) {
    return sendFrame(0x1, payload);
}

core::Result<std::string> CdpWebSocket::receiveText(int timeoutMs) {
    std::string assembled;
    std::vector<uint8_t> buffer(4096);
    for (;;) {
        size_t consumed = 0;
        const core::Result<WsFrame> frame = parseServerFrame(pending_.data(), pending_.size(), &consumed);
        if (frame.hasValue()) {
            pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(consumed));
            const WsFrame& message = frame.value();
            if (message.opcode == 0x8) {
                close();
                return core::Error(core::ErrorCode::SOCKET_CLOSED, "the browser closed the debug connection");
            }
            if (message.opcode == 0x9) {
                // Ping: answer with the same payload so Chrome keeps the
                // connection open between polls.
                const core::Result<size_t> pong = sendFrame(0xA, message.payload);
                if (pong.hasError()) {
                    return pong.error();
                }
                continue;
            }
            if (message.opcode != 0x1 && message.opcode != 0x0) {
                continue; // pong, or something CDP does not send
            }
            assembled += message.payload;
            if (message.final) {
                return assembled;
            }
            continue;
        }
        if (frame.error().code() == core::ErrorCode::PACKET_TRUNCATED) {
            const core::Result<size_t> read = socket_->receiveBlocking(buffer, timeoutMs);
            if (read.hasError()) {
                return read.error();
            }
            if (read.value() == 0) {
                close();
                return core::Error(core::ErrorCode::SOCKET_CLOSED, "the browser closed the debug connection");
            }
            pending_.insert(pending_.end(), buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(read.value()));
            continue;
        }
        return frame.error();
    }
}

void CdpWebSocket::close() {
    if (socket_ != nullptr) {
        socket_->close();
        socket_.reset();
    }
}

std::vector<uint8_t> CdpWebSocket::frameText(std::string_view payload) {
    return frameWith(0x1, payload);
}

core::Result<WsFrame> CdpWebSocket::parseServerFrame(const uint8_t* data, size_t size, size_t* consumed) {
    *consumed = 0;
    if (size < 2) {
        return core::Error(core::ErrorCode::PACKET_TRUNCATED, "incomplete frame");
    }
    WsFrame frame;
    frame.final = (data[0] & 0x80) != 0;
    frame.opcode = data[0] & 0x0F;
    const bool masked = (data[1] & 0x80) != 0;
    uint64_t length = data[1] & 0x7F;
    size_t offset = 2;
    if (length == 126) {
        if (size < offset + 2) {
            return core::Error(core::ErrorCode::PACKET_TRUNCATED, "incomplete frame");
        }
        length = (static_cast<uint64_t>(data[offset]) << 8) | data[offset + 1];
        offset += 2;
    } else if (length == 127) {
        if (size < offset + 8) {
            return core::Error(core::ErrorCode::PACKET_TRUNCATED, "incomplete frame");
        }
        length = 0;
        for (int i = 0; i < 8; ++i) {
            length = (length << 8) | data[offset + static_cast<size_t>(i)];
        }
        offset += 8;
    }
    if (length > kMaxFrameBytes) {
        return core::Error(core::ErrorCode::PACKET_TOO_LARGE, "the debug frame is larger than any CDP reply");
    }
    std::array<uint8_t, 4> key = {};
    if (masked) {
        if (size < offset + 4) {
            return core::Error(core::ErrorCode::PACKET_TRUNCATED, "incomplete frame");
        }
        for (int i = 0; i < 4; ++i) {
            key[static_cast<size_t>(i)] = data[offset + static_cast<size_t>(i)];
        }
        offset += 4;
    }
    if (size < offset + static_cast<size_t>(length)) {
        return core::Error(core::ErrorCode::PACKET_TRUNCATED, "incomplete frame");
    }
    frame.payload.resize(static_cast<size_t>(length));
    for (uint64_t i = 0; i < length; ++i) {
        const size_t at = offset + static_cast<size_t>(i);
        frame.payload[static_cast<size_t>(i)] =
            masked ? static_cast<char>(data[at] ^ key[i % 4]) : static_cast<char>(data[at]);
    }
    *consumed = offset + static_cast<size_t>(length);
    return frame;
}

core::Result<size_t> CdpWebSocket::sendFrame(uint8_t opcode, std::string_view payload) {
    const std::vector<uint8_t> frame = frameWith(opcode, payload);
    const core::Result<size_t> sent = socket_->sendBlocking(
        std::span<const uint8_t>(frame.data(), frame.size()), 10000);
    if (sent.hasError()) {
        return sent.error();
    }
    if (sent.value() != frame.size()) {
        return core::Error(core::ErrorCode::SOCKET_CLOSED, "the browser took only part of the frame");
    }
    return sent.value();
}

} // namespace zephyr::ui::cdp
