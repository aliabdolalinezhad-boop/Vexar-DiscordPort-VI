#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace vexar {

struct PublishResult {
    enum class State { Pending, Published, Failed };

    State state = State::Pending;
    std::string error;
};

class DiscordPresence {
public:
    DiscordPresence(std::uint64_t applicationId, const std::string& assetKey,
                    std::uint64_t startUnixSeconds);
    ~DiscordPresence();

    DiscordPresence(const DiscordPresence&) = delete;
    DiscordPresence& operator=(const DiscordPresence&) = delete;

    std::shared_ptr<const PublishResult> publish(std::string_view details = {});
    void poll();
    void clear();

private:
    bool connect();
    bool send(std::uint32_t opcode, const std::string& body);
    void sendActivity();
    void handle(std::uint32_t opcode, const std::string& body);
    void fail(std::string error);
    void disconnect();

    std::uint64_t applicationId_;
    std::string activityFields_;
    std::string details_;
    void* pipe_;
    bool ready_ = false;
    std::string received_;
    std::shared_ptr<PublishResult> pending_;
    std::string nonce_;
    std::uint64_t sequence_ = 0;
};

}
