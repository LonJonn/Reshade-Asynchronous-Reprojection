#pragma once
#include "presenter/renderer.hpp"
#include "presenter/latewarp_state.hpp"
#include "presenter/nvidia_presenter.hpp"

namespace fw::presenter {

struct WarpResult {
    bool warped = false;
    HybridDecision hybrid_decision{};
    bool hybrid_vm_used = false;
};

struct LatewarpSession {
    void initialize(Renderer& renderer);

    Latewarp12 latewarp;
    // NVIDIA Latewarp 310.7 or later is the only warp (E038): found, checked on disk, loaded, checked again. Where any of it fails the
    // presenter steps aside and the game's own picture shows - see latewarp_state.hpp.
    LatewarpState latewarp_state;
    int hybrid_ui_premul = -1;
    bool hybrid_module_logged = false;
    NvidiaHybridLogState hybrid_log_state{};
    ModuleExpectation hybrid_expect{};
    double latewarp_release_next = 0, latewarp_told = 0;
    std::uint32_t hybrid_vm_warps_total = 0;
};

}  // namespace fw::presenter
