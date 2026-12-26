// The ReShade events a file listens to, listed once: add() registers them in their order, remove() takes them back, the last one first.
//   using Events = EventList<FW_ON(draw, kHudLayerEvents, on_draw), FW_ON(barrier, kHudLayerEvents, on_barrier)>;
#pragma once
#include "addon/diagnostics/game_cost.hpp"
#include <reshade.hpp>

namespace fw {
template <reshade::addon_event E, auto Fn> struct On;
template <class... Events> struct EventList {
    static void add() {}
    static void remove() {}
};
template <reshade::addon_event E, auto Fn, class... Rest> struct EventList<On<E, Fn>, Rest...> {
    static void add() { reshade::register_event<E>(Fn); EventList<Rest...>::add(); }
    static void remove() { EventList<Rest...>::remove(); reshade::unregister_event<E>(Fn); }
};
}  // namespace fw
#define FW_ON(event, cost, fn) ::fw::On<reshade::addon_event::event, FW_TIMED(cost, fn)>
