#include "discord_presence.h"

#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>

namespace {

using namespace std::chrono_literals;

constexpr char defaultAssetKey[] = "cover";
constexpr std::uint64_t defaultDuration = 90;
constexpr std::uint64_t maxDuration = 600;

using vexar::PublishResult;

std::atomic_bool stopRequested = false;

void requestStop(int) {
    stopRequested.store(true, std::memory_order_relaxed);
}

bool parsePositiveInteger(std::string_view text, std::uint64_t& value) {
    const auto* end = text.data() + text.size();
    const auto [parsed, error] = std::from_chars(text.data(), end, value);
    return error == std::errc{} && parsed == end && value > 0;
}

void printUsage(std::ostream& output) {
    output << "Usage: VexarDiscordPortVIPresence <application-id> [asset-key] [duration-seconds]\n"
           << "Default asset key: " << defaultAssetKey << ". Use an empty key to test without artwork.\n"
           << "Default duration: " << defaultDuration << " seconds. Press Ctrl+C to clear early.\n";
}

void pumpCallbacks(vexar::DiscordPresence& presence) {
    presence.poll();
    std::this_thread::sleep_for(50ms);
}

}  // namespace

int main(int argc, char* argv[]) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        printUsage(std::cout);
        return 0;
    }

    std::uint64_t applicationId = 0;
    std::uint64_t duration = defaultDuration;
    if (argc < 2 || argc > 4 || !parsePositiveInteger(argv[1], applicationId) ||
        (argc == 4 && (!parsePositiveInteger(argv[3], duration) || duration > maxDuration))) {
        printUsage(std::cerr);
        return 2;
    }

    const std::string assetKey = argc >= 3 ? argv[2] : defaultAssetKey;
    std::signal(SIGINT, requestStop);
    std::signal(SIGTERM, requestStop);

    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto start = std::chrono::duration_cast<std::chrono::seconds>(now).count();
    vexar::DiscordPresence presence(applicationId, assetKey, start);
    const auto result = presence.publish();

    const auto publishDeadline = std::chrono::steady_clock::now() + 10s;
    while (result->state == PublishResult::State::Pending &&
           !stopRequested.load(std::memory_order_relaxed) &&
           std::chrono::steady_clock::now() < publishDeadline) {
        pumpCallbacks(presence);
    }

    const bool published = result->state == PublishResult::State::Published;
    if (published) {
        std::cout << "Playing activity published for " << duration << " seconds." << std::endl;
        const auto clearDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(duration);
        while (!stopRequested.load(std::memory_order_relaxed) &&
               std::chrono::steady_clock::now() < clearDeadline) {
            pumpCallbacks(presence);
        }
    } else if (result->state == PublishResult::State::Failed) {
        std::cerr << "Discord RPC failed: " << result->error << '\n';
    } else if (!stopRequested.load(std::memory_order_relaxed)) {
        std::cerr << "Discord did not acknowledge the activity within 10 seconds.\n";
    }

    presence.clear();
    const auto drainDeadline = std::chrono::steady_clock::now() + 1s;
    while (std::chrono::steady_clock::now() < drainDeadline) {
        pumpCallbacks(presence);
    }
    std::cout << "Presence clear requested." << std::endl;
    return published ? 0 : 1;
}
