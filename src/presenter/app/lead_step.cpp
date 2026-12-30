// E140, the mouse lead's part in the presenter: what each image was lent, taken out of its camera before anything learns from it, and the word
// to the add-on whether to lend (shared/mouse_lead.hpp).
#include "presenter/app/loop_state.hpp"

namespace fw::presenter {

mouselead::Channel* LoopState::lead_channel() {
    if (lead) return lead;
    const double now = now_seconds();
    if (now < lead_look_at) return nullptr;
    lead_look_at = now + 1;
    const HANDLE map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, mouselead::map_name(g_app.pid).c_str());
    if (!map) return nullptr;
    auto* const c = static_cast<mouselead::Channel*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(mouselead::Channel)));
    CloseHandle(map);
    if (!c) return nullptr;
    if (c->magic != mouselead::kMagic || c->version != mouselead::kVersion) { UnmapViewOfFile(c); return nullptr; }
    lead_told = c->written;
    lead_strength.recall(lead_saved = load_lead());
    c->learned_ms = lead_saved;
    if (lead_saved > 0) logf("mouse lead: %.0f ms ahead remembered from an earlier start", lead_saved);
    return lead = c;  // (mapped until the presenter ends)
}

// Every refresh, after PredictFeed: whether the turn per count is known well enough to lend by, and the reads that gave or took to mouse.csv.
void LoopState::publish_lead() {
    mouselead::Channel* const c = lead_channel();
    if (!c) return;
    const float* const per = source_update.turn_per_count;
    const LONG why = frame_generation ? mouselead::kGenerated : engine_tells ? mouselead::kAdapterTells
                   : !times_learned || per[0] == 0 ? mouselead::kLearning : mouselead::kOn;
    c->per_count[0] = why == mouselead::kOn ? per[0] : 0;
    c->per_count[1] = why == mouselead::kOn ? per[1] : 0;
    InterlockedExchange(&c->reason, why);
    InterlockedExchange64(&c->published_qpc, qpc_now());
    // How far ahead suits the player: judged also while it is set by hand (the menu says both). Not while a button is held: nothing is lent then.
    lead_strength.add(sh.feed, sh.settings, qpc_now(), g_qpc_frequency, per,
                      c->wanted && why == mouselead::kOn && sh.feed.ok && !sh.overlay_open && c->state != mouselead::kButton);
    c->learned_ms = lead_strength.ms();
    if (const double now = now_seconds(); now >= lead_save_at) {
        lead_save_at = now + 10;
        if (lead_strength.sure() && std::fabs(lead_strength.ms() - lead_saved) > 0.5f) {
            save_lead(lead_saved = lead_strength.ms());
            logf("mouse lead: %.1f ms ahead suits this player (the camera shown runs %.1f ms ahead)", lead_saved, sh.feed.ahead_ms);
        }
    }
    const LONG64 n = c->written;
    if (n - lead_told > mouselead::kRing - 16) lead_told = n - mouselead::kRing + 16;
    for (; lead_told < n; ++lead_told) {
        const mouselead::Entry e = c->ring[lead_told % mouselead::kRing];
        const long x = e.lent[0] - lead_was[0], y = e.lent[1] - lead_was[1];
        lead_was[0] = e.lent[0]; lead_was[1] = e.lent[1];
        if ((x || y) && rec(g_app.csv_mouse)) wr(g_app.csv_mouse, "%lld,%ld,%ld,1,3\n", static_cast<long long>(e.qpc), x, y);
    }
}

// The image as one drawn with its view turned from the aim, by what the game was lent when it read the mouse for it.
CameraUpdate LoopState::lent_image(CameraUpdate u, const SlotMeta& m, const Camera& cam, const CameraBasis& basis) {
    const mouselead::Channel* const c = lead_channel();
    if (!c || !c->written || !camera_known(cam) || view_mode(u.active)) { lent_images.reset(); lead_frame = 0; return u; }
    const bool marked = m.qpc_sim_start != 0;
    const double stamp = seconds(marked ? m.qpc_sim_start : m.qpc_constants);
    // (by the image before: this one's own is learned from the aim found here)
    if (times_learned) {
        lead_wait = marked && mouse_clock.at_stamp() ? 0 : mouse_clock.wait();
        for (int k = 0; k < 2; ++k) if (source_update.turn_per_count[k] != 0) lead_per[k] = source_update.turn_per_count[k];
    }
    const Vec3 up = g_app.model.world_up();
    const bool follows = lead_frame && m.frame_id > lead_frame && m.frame_id < lead_frame + 8 && !cam.reset && (!cam.estimated || camera_exact_now);
    const double turned[2] = {follows ? yaw_between(lead_camera.fwd, basis.fwd, up) : 0, follows ? elevation(basis.fwd, up) - elevation(lead_camera.fwd, up) : 0};
    const LentImages::Found f = lent_images.find(*c, std::int64_t((stamp - lead_wait) * double(g_qpc_frequency)), g_qpc_frequency, turned, lead_per, follows);
    const double step = follows ? stamp - lead_stamp : 0;
    lead_camera = basis; lead_frame = m.frame_id; lead_stamp = stamp;
    if (!f.any) return u;
    const double yaw = f.lent[0] * lead_per[0], pitch = f.lent[1] * lead_per[1];
    if (yaw == 0 && pitch == 0) {
        // (nothing lent for a moment - a shot, a pause: the time shown stays where it is. For longer: as in a game without a view turned ahead)
        lead_idle += f.hand_moved ? std::clamp(step, 0.0, 0.1) : 0.0;
        if (c->wanted && turned_images.on && lead_idle < 0.6 && c->state != mouselead::kAdapterTurns) u.reason = kViewStationary;
        return u;
    }
    lead_idle = 0;
    const auto axes = [](const CameraBasis& b) {
        ViewAxes a;
        const Vec3* const from[3] = {&b.right, &b.up, &b.fwd};
        float* const to[3] = {a.right, a.up, a.fwd};
        for (int i = 0; i < 3; ++i) { to[i][0] = float(from[i]->x); to[i][1] = float(from[i]->y); to[i][2] = float(from[i]->z); }
        return a;
    };
    u.render = axes(basis);
    u.game = axes(apply_rotation(basis, up, -yaw, -pitch, basis.pos));
    u.active = kCameraMouse;
    u.reason = kFeedOn;
    u.read_qpc = f.read;
    u.unread[0] = u.unread[1] = 0;
    u.forecast[0] = float(f.lent[0]); u.forecast[1] = float(f.lent[1]);
    u.applied[0] = float(yaw); u.applied[1] = float(pitch);
    return u;
}

}  // namespace fw::presenter
