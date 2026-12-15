#pragma once

#include <windows.h>

#include <cwchar>

namespace vexar {

enum class GameplayState : unsigned {
    Unknown,
    OnFoot,
    Walking,
    Running,
    Driving,
    Passenger,
    Swimming,
    Motorcycling,
    Cycling,
    Boating,
    Flying,
    InAircraft,
    Loading,
    Cutscene,
};
static_assert(static_cast<unsigned>(GameplayState::Cutscene) <= 0xF);

enum class Region : unsigned { Unknown, ViceCity, ViceBeachOrKeys, SouthCoast, PortGellhorn, Highlands };

struct GameplayActivity {
    GameplayState state = GameplayState::Unknown;
    Region region = Region::Unknown;

    bool operator==(const GameplayActivity&) const = default;
};

inline void gameplayMappingName(wchar_t (&name)[64], DWORD runnerPid) {
    std::swprintf(name, 64, L"Local\\VexarDiscordPortVI-Gameplay-v1-%lu", runnerPid);
}

inline LONG64 packGameplay(GameplayActivity activity, ULONGLONG sampledAt) {
    return static_cast<LONG64>((sampledAt << 8) | (static_cast<unsigned>(activity.region) << 4) |
                               static_cast<unsigned>(activity.state));
}

inline GameplayActivity readGameplay(volatile LONG64* sample) {
    if (!sample) {
        return {};
    }
    const auto value = static_cast<ULONGLONG>(InterlockedCompareExchange64(sample, 0, 0));
    const auto sampledAt = value >> 8;
    if (!sampledAt || GetTickCount64() - sampledAt > 5000) {
        return {};
    }
    return {static_cast<GameplayState>(value & 0xF), static_cast<Region>((value >> 4) & 0xF)};
}

}  // namespace vexar
