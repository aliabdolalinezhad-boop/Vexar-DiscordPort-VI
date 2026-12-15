#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "discord_presence.h"

#include <cstring>
#include <format>
#include <string_view>

namespace vexar {

namespace {

enum Opcode : std::uint32_t { Handshake = 0, Frame = 1, Close = 2, Ping = 3, Pong = 4 };

constexpr char gameName[] = "Grand Theft Auto VI";
constexpr std::size_t headerSize = 8;

std::string escape(std::string_view text) {
    std::string escaped;
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            escaped += '\\';
            escaped += c;
        } else if (byte < 0x20) {
            escaped += std::format("\\u{:04x}", byte);
        } else {
            escaped += c;
        }
    }
    return escaped;
}

std::string field(std::string_view json, std::string_view key) {
    const auto marker = std::format("\"{}\":\"", key);
    auto position = json.find(marker);
    if (position == std::string_view::npos) {
        return {};
    }

    std::string value;
    for (position += marker.size(); position < json.size() && json[position] != '"'; ++position) {
        if (json[position] == '\\' && position + 1 < json.size()) {
            ++position;
        }
        value += json[position];
    }
    return value;
}

}

DiscordPresence::DiscordPresence(std::uint64_t applicationId, const std::string& assetKey,
                                 std::uint64_t startUnixSeconds)
    : applicationId_(applicationId), pipe_(INVALID_HANDLE_VALUE) {
    std::string assets;
    if (!assetKey.empty()) {
        assets = std::format(R"(,"assets":{{"large_image":"{}","large_text":"{}"}})",
                             escape(assetKey), gameName);
    }
    activityFields_ = std::format(R"("name":"{}","timestamps":{{"start":{}}}{})", gameName,
                                  startUnixSeconds * 1000, assets);
}

DiscordPresence::~DiscordPresence() {
    disconnect();
}

std::shared_ptr<const PublishResult> DiscordPresence::publish(std::string_view details) {
    details_ = details;
    pending_ = std::make_shared<PublishResult>();
    nonce_ = std::to_string(++sequence_);

    if (pipe_ == INVALID_HANDLE_VALUE) {
        if (!connect()) {
            fail("Discord is not running or refused the connection.");
        }
    } else if (ready_) {
        sendActivity();
    }
    return pending_;
}

void DiscordPresence::poll() {
    if (pipe_ == INVALID_HANDLE_VALUE) {
        return;
    }

    DWORD available = 0;
    if (!PeekNamedPipe(pipe_, nullptr, 0, nullptr, &available, nullptr)) {
        fail("Discord closed the connection.");
        return;
    }

    if (available > 0) {
        const auto offset = received_.size();
        received_.resize(offset + available);
        DWORD read = 0;
        if (!ReadFile(pipe_, received_.data() + offset, available, &read, nullptr)) {
            fail("Discord closed the connection.");
            return;
        }
        received_.resize(offset + read);
    }

    while (received_.size() >= headerSize) {
        std::uint32_t opcode = 0;
        std::uint32_t length = 0;
        std::memcpy(&opcode, received_.data(), sizeof(opcode));
        std::memcpy(&length, received_.data() + sizeof(opcode), sizeof(length));
        if (received_.size() - headerSize < length) {
            break;
        }

        const auto body = received_.substr(headerSize, length);
        received_.erase(0, headerSize + length);
        handle(opcode, body);
    }
}

void DiscordPresence::clear() {
    if (pipe_ == INVALID_HANDLE_VALUE || !ready_) {
        return;
    }

    send(Frame, std::format(R"({{"cmd":"SET_ACTIVITY","args":{{"pid":{}}},"nonce":"{}"}})",
                            GetCurrentProcessId(), ++sequence_));
}

bool DiscordPresence::connect() {
    for (int index = 0; index < 10; ++index) {
        const auto name = std::format(L"\\\\.\\pipe\\discord-ipc-{}", index);
        const auto pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                      OPEN_EXISTING, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            continue;
        }

        pipe_ = pipe;
        if (send(Handshake, std::format(R"({{"v":1,"client_id":"{}"}})", applicationId_))) {
            return true;
        }
        disconnect();
    }
    return false;
}

bool DiscordPresence::send(std::uint32_t opcode, const std::string& body) {
    const auto length = static_cast<std::uint32_t>(body.size());
    std::string frame(headerSize, '\0');
    std::memcpy(frame.data(), &opcode, sizeof(opcode));
    std::memcpy(frame.data() + sizeof(opcode), &length, sizeof(length));
    frame += body;

    DWORD written = 0;
    return WriteFile(pipe_, frame.data(), static_cast<DWORD>(frame.size()), &written, nullptr) &&
           written == frame.size();
}

void DiscordPresence::sendActivity() {
    const auto detailsField = details_.empty() ? std::string{}
        : std::format(R"(,"details":"{}")", escape(details_));
    const auto body = std::format(R"({{"cmd":"SET_ACTIVITY","args":{{"pid":{},"activity":{{{}{}}}}},"nonce":"{}"}})",
                                  GetCurrentProcessId(), activityFields_, detailsField, nonce_);
    if (!send(Frame, body)) {
        fail("Discord closed the connection.");
    }
}

void DiscordPresence::handle(std::uint32_t opcode, const std::string& body) {
    if (opcode == Ping) {
        send(Pong, body);
        return;
    }

    if (opcode == Close) {
        const auto message = field(body, "message");
        fail(message.empty() ? "Discord closed the connection." : message);
        return;
    }

    if (opcode != Frame) {
        return;
    }

    const auto event = field(body, "evt");
    if (event == "READY") {
        ready_ = true;
        if (pending_ && pending_->state == PublishResult::State::Pending) {
            sendActivity();
        }
        return;
    }

    if (!pending_ || pending_->state != PublishResult::State::Pending || field(body, "nonce") != nonce_) {
        return;
    }

    if (event == "ERROR") {
        fail(field(body, "message"));
        return;
    }
    pending_->state = PublishResult::State::Published;
}

void DiscordPresence::fail(std::string error) {
    disconnect();
    if (pending_ && pending_->state == PublishResult::State::Pending) {
        pending_->error = std::move(error);
        pending_->state = PublishResult::State::Failed;
    }
}

void DiscordPresence::disconnect() {
    if (pipe_ != INVALID_HANDLE_VALUE) {
        CloseHandle(pipe_);
        pipe_ = INVALID_HANDLE_VALUE;
    }
    ready_ = false;
    received_.clear();
}

}
