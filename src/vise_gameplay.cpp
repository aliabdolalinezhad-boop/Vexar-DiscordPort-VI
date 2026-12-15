#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "gameplay_activity.h"

#include <vise_game.hpp>

#include <cmath>

namespace {

using vexar::GameplayActivity;
using vexar::GameplayState;
using vexar::Region;
using vise::game::NativeInvoker;
namespace natives = vise::natives;

// GTA VI 1.0.2.1 eVehicleClass table.
enum class VehicleClass : std::int32_t {
    Motorcycle = 8,
    Bicycle = 13,
    Boat = 14,
    Helicopter = 15,
    Plane = 16,
};

vise_handle_t tick{};
ULONGLONG nextSample = 0;
wchar_t mappingName[64]{};

Region findRegion(vise::Vec3 position) {
    const auto [x, y, z] = position;
    if (!(x >= -10156.0f && x <= 4712.0f && y >= -8574.0f && y <= 10742.0f) ||
        !std::isfinite(z) || (x == 0.0f && y == 0.0f && z == 0.0f)) {
        return Region::Unknown;
    }
    if ((y <= -4500.0f && x >= -4500.0f) || (x >= 0.0f && y >= -4500.0f && y <= 2500.0f)) {
        return Region::ViceBeachOrKeys;
    }
    if (y < -2200.0f) {
        return Region::SouthCoast;
    }
    if (x <= -5600.0f) {
        return Region::PortGellhorn;
    }
    return y >= 2400.0f ? Region::Highlands : Region::ViceCity;
}

GameplayState findDrivingState(NativeInvoker native, vise::NativeHandle vehicle) {
    const auto vehicleClass = native.try_call<std::int32_t>(natives::VEHICLE::GET_VEHICLE_CLASS, vehicle);
    switch (static_cast<VehicleClass>(vehicleClass.value_or(-1))) {
    case VehicleClass::Motorcycle: return GameplayState::Motorcycling;
    case VehicleClass::Bicycle: return GameplayState::Cycling;
    case VehicleClass::Boat: return GameplayState::Boating;
    case VehicleClass::Helicopter:
    case VehicleClass::Plane:
        return native.call<bool>(natives::ENTITY::IS_ENTITY_IN_AIR, vehicle)
            ? GameplayState::Flying : GameplayState::InAircraft;
    default: return GameplayState::Driving;
    }
}

GameplayState findMovement(NativeInvoker native, vise::NativeHandle ped) {
    const auto inVehicle = native.try_call<bool>(natives::PED::IS_PED_IN_ANY_VEHICLE,
                                                 ped, false, false, false);
    if (!inVehicle) {
        return GameplayState::Unknown;
    }
    if (*inVehicle) {
        const auto vehicle = native.call<vise::NativeHandle>(natives::PED::GET_VEHICLE_PED_IS_USING,
                                                             ped, false);
        if (!vehicle.valid()) {
            return GameplayState::Unknown;
        }
        const auto driver = native.try_call<vise::NativeHandle>(natives::VEHICLE::GET_PED_IN_VEHICLE_SEAT,
                                                                vehicle, std::int32_t{-1});
        if (!driver) {
            return GameplayState::Unknown;
        }
        if (driver->lo != ped.lo || driver->hi != ped.hi) {
            return GameplayState::Passenger;
        }
        return findDrivingState(native, vehicle);
    }
    if (native.call<bool>(natives::PED::IS_PED_SWIMMING, ped)) {
        return GameplayState::Swimming;
    }
    if (!native.call<bool>(natives::PED::IS_PED_ON_FOOT, ped)) {
        return GameplayState::Unknown;
    }
    const auto speed = native.call<float>(natives::ENTITY::GET_ENTITY_SPEED, ped);
    if (speed >= 2.5f) {
        return GameplayState::Running;
    }
    return speed >= 0.3f ? GameplayState::Walking : GameplayState::OnFoot;
}

GameplayActivity sampleGameplay(const vise_host_api_v1* host) {
    const NativeInvoker native(host);
    if (native.call<bool>(natives::DLC::GET_IS_INITIAL_LOADING_SCREEN_ACTIVE) ||
        native.call<bool>(natives::DLC::GET_IS_LOADING_SCREEN_ACTIVE)) {
        return {GameplayState::Loading};
    }
    if (native.call<bool>(natives::ANIMSCENE::_IS_CUTSCENE_PLAYING)) {
        return {GameplayState::Cutscene};
    }
    if (!native.call<bool>(natives::CAMERA::IS_SCREEN_FADED_IN)) {
        return {};
    }
    const auto ped = native.call<vise::NativeHandle>(natives::PLAYER::PLAYER_PED_ID);
    if (!ped.valid() || !native.call<bool>(natives::ENTITY::DOES_ENTITY_EXIST, ped)) {
        return {};
    }
    const auto state = findMovement(native, ped);
    if (state == GameplayState::Unknown) {
        return {};
    }
    const auto coords = native.try_call<vise::Vec3>(natives::ENTITY::GET_ENTITY_COORDS, ped, true);
    return {state, coords ? findRegion(*coords) : Region::Unknown};
}

void VISE_CALL onTick(void* user, double) {
    const auto now = GetTickCount64();
    if (now < nextSample) {
        return;
    }
    nextSample = now + 1000;

    const auto mapping = OpenFileMappingW(FILE_MAP_WRITE, FALSE, mappingName);
    if (!mapping) {
        return;
    }
    if (const auto view = MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(LONG64))) {
        const auto activity = sampleGameplay(static_cast<const vise_host_api_v1*>(user));
        InterlockedExchange64(static_cast<LONG64*>(view), vexar::packGameplay(activity, now));
        UnmapViewOfFile(view);
    }
    CloseHandle(mapping);
}

}  // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    const vise::Host api(host);
    if (const auto status = api.check(); status != VISE_OK) {
        return status;
    }
    if (!host->unregister_tick || !host->invoke_native || !api.has_capability("script_tick")) {
        return VISE_ERR_NOT_SUPPORTED;
    }
    if (const auto status = vise::fill_info(info, "Vexar DiscordPort VI", "1.0.0", "Vexar DiscordPort VI"); status != VISE_OK) {
        return status;
    }
    vexar::gameplayMappingName(mappingName, GetCurrentProcessId());
    nextSample = 0;
    return api.register_tick(onTick, const_cast<vise_host_api_v1*>(host), &tick);
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    vise::Host(host).unregister_tick(tick);
    tick = {};
}
