#pragma once
// Points of a game's frame the add-on already sees (Streamline's markers and constants, the present), for a diagnostic observer.
// None set (always, unless a probe was asked for in the ini): one relaxed load and a compare at each.
#include "shared/protocol.hpp"
#include <atomic>
#include <cstdint>

namespace fw::frame_points {

enum Point : std::uint8_t {  // (0-5: Streamline's own marker numbers)
    kSimulationStart = 0, kSimulationEnd = 1, kRenderSubmitStart = 2, kRenderSubmitEnd = 3, kPresentStart = 4, kPresentEnd = 5,
    kConstants = 6,       // slSetConstants: the frame's camera handed over (camera: as read, not nullptr)
    kReShadePresent = 7,  // ReShade's present event (frame: the newest frame seen)
};
using Observer = void (*)(Point point, std::uint32_t frame, const Camera* camera);
inline std::atomic<Observer> g_observer{nullptr};
inline void at(Point point, std::uint32_t frame, const Camera* camera = nullptr) {
    if (const Observer o = g_observer.load(std::memory_order_relaxed)) o(point, frame, camera);
}

}  // namespace fw::frame_points
