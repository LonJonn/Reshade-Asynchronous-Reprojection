#pragma once
// The game adapters' host, without ReShade (host.cpp wires it to ReShade's events): which adapter the game gets, whether
// it is trusted, and which of its capabilities are switched on. Header-only so the tests can run it without a game.
#include "addon/adapters/adapter.hpp"
#include <cwctype>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace fw::adapters {

// The adapter for the game: -1 none. setting is [FrameWarp] Adapter: empty or "auto" - the first whose matches() says
// yes; "off" - none; an id - that one, matching or not (to try an adapter on a game it does not know).
inline int select_adapter(const std::vector<AdapterDescriptor>& table, const GameInfo& game, const std::string& setting) {
    if (setting == "off") return -1;
    if (setting.empty() || setting == "auto") {
        for (std::size_t i = 0; i < table.size(); ++i)
            if (table[i].matches && table[i].matches(game)) return static_cast<int>(i);
        return -1;
    }
    for (std::size_t i = 0; i < table.size(); ++i)
        if (setting == table[i].id) return static_cast<int>(i);
    return -1;
}

// The game's traits: its adapter's, whatever the switches say.
inline GameTraits game_traits(const std::vector<AdapterDescriptor>& table, const GameInfo& game) {
    const int i = select_adapter(table, game, {});
    return i >= 0 ? table[i].traits : GameTraits{};
}

// The file name of a path, lower case (for matches()).
inline std::wstring exe_name(const std::wstring& path) {
    const std::size_t slash = path.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
    for (auto& c : name) c = static_cast<wchar_t>(std::towlower(c));
    return name;
}

// The capabilities switched on: each one unless [FrameWarp] Adapter<Name> is "0". read(key) gives the setting's first
// character (0: not set).
inline std::uint32_t enabled_capabilities(std::uint32_t offered, const std::function<char(const std::string& key)>& read) {
    std::uint32_t on = 0;
    for (int bit = 0; bit < kCapabilityCount; ++bit) {
        const std::uint32_t cap = 1u << bit;
        if (!(offered & cap)) continue;
        if (read && read(std::string("Adapter") + capability_name(bit)) == '0') continue;
        on |= cap;
    }
    return on;
}

// Trust in the adapter, from its verdicts frame by frame. It starts on probation (nothing it says is used), is trusted
// once it was confirmed on kConfirmFrames frames, and is let go for the run when it was contradicted on kContradictLimit
// of its last kWindow frames with a verdict. Frames without a verdict (kNotSeen) count for nothing either way. reset()
// (a new device or resolution) puts it on probation again - unless it was let go.
class Health {
public:
    enum State : std::uint8_t { kProbation, kHealthy, kDetached };
    static constexpr int kConfirmFrames = 30;
    static constexpr int kWindow = 60;
    static constexpr int kContradictLimit = 10;

    State state() const { return state_; }
    void add(Verdict v) {
        if (state_ == kDetached || v == Verdict::kNotSeen) return;
        recent_.push_back(v == Verdict::kContradicted);
        if (recent_.size() > static_cast<std::size_t>(kWindow)) recent_.pop_front();
        int contradicted = 0;
        for (const bool c : recent_) contradicted += c ? 1 : 0;
        if (contradicted >= kContradictLimit) { state_ = kDetached; return; }
        if (v == Verdict::kConfirmed && state_ == kProbation && ++confirmed_ >= kConfirmFrames) state_ = kHealthy;
    }
    void reset() {
        if (state_ == kDetached) return;
        state_ = kProbation;
        confirmed_ = 0;
        recent_.clear();
    }
    void detach() { state_ = kDetached; }

private:
    State state_ = kProbation;
    int confirmed_ = 0;
    std::deque<bool> recent_;
};
inline const char* health_name(Health::State s) {
    return s == Health::kHealthy ? "trusted" : s == Health::kDetached ? "let go" : "checking";
}

// Whether any capability switched on needs the frame's draws, targets and pipelines. Otherwise only the present and a new swap
// chain are listened to: a game recording on many threads is not made to take the host's lock at every bind for nothing.
// (a first person told by one of the frame's planes needs none of its own: host.cpp follows a G-buffer target by the wide binds alone)
inline bool needs_draw_events(std::uint32_t enabled, PlaneSignal::Source plane = PlaneSignal::kNone) {
    if (plane != PlaneSignal::kNone) enabled &= ~std::uint32_t(kCapFirstPerson);
    return (enabled & (kCapHud | kCapFirstPerson | kCapSceneBehind | kCapOverlays)) != 0;
}

// The ReShade events, registered only when the game has an adapter (host.cpp; the tests count the calls).
class Registrar {
public:
    virtual ~Registrar() = default;
    virtual void register_events() = 0;
    virtual void unregister_events() = 0;
};

class HostCore {
public:
    HostCore() = default;
    HostCore(const HostCore&) = delete;  // (its output gate points back at it)
    HostCore& operator=(const HostCore&) = delete;
    // Picks the game's adapter and, when there is one, registers the events. read: [FrameWarp] values by key (the
    // whole string; empty when not set).
    void init(const std::vector<AdapterDescriptor>& table, const GameInfo& game, const std::function<std::string(const std::string&)>& read,
              Registrar& registrar) {
        shutdown();
        const int chosen = select_adapter(table, game, read ? read("Adapter") : std::string());
        if (chosen < 0) return;
        adapter_ = table[chosen].create ? table[chosen].create() : nullptr;
        if (!adapter_) return;
        descriptor_ = &table[chosen];
        enabled_ = enabled_capabilities(adapter_->capabilities(), [&](const std::string& key) {
            const std::string v = read ? read(key) : std::string();
            return v.empty() ? '\0' : v[0];
        });
        started_ = enabled_;
        health_ = first_ = Health();
        faulted_ = saw_first_ = false;
        registrar_ = &registrar;
        registrar_->register_events();
    }
    void shutdown() {
        if (registrar_) registrar_->unregister_events();
        registrar_ = nullptr;
        adapter_.reset();
        descriptor_ = nullptr;
        enabled_ = started_ = 0;
        gate_.hud.clear();
    }

    // E096: capabilities switched off while the game runs (Settings::adapter_off), and on again: only those the game was started with, whose
    // events are registered. The adapter goes on being told the frame and being checked, so it is as trusted as before when it is back.
    bool set_off(std::uint32_t off) {  // (true: something changed)
        const std::uint32_t before = enabled_;
        enabled_ = started_ & ~off;
        return enabled_ != before;
    }
    void on_event(const AdapterEvent& event) {
        if (!adapter_ || faulted_) return;
        adapter_->on_event(event, gate_);
        if (event.kind == EventKind::kDraw && !event.deferred && (started_ & kCapFirstPerson) && !saw_first_)
            saw_first_ = adapter_->first_person_draw(event);
        if (event.kind == EventKind::kPresent) {
            health_.add(adapter_->end_frame());
            if (saw_first_) {
                float lo = 0, hi = 0;
                first_.add(adapter_->first_person_depth(lo, hi) && lo >= 0 && hi <= 1 && hi > lo
                               ? Verdict::kConfirmed : Verdict::kContradicted);
            }
            saw_first_ = false;
        }
    }
    // What the adapter handed on since the last call, kept only where gives() allowed it (host.cpp passes it on to the
    // producer outside its lock).
    struct HudOut {
        std::uint64_t context, picture;
        HudBefore kind;
    };
    std::vector<HudOut> take_outputs() {
        std::vector<HudOut> out;
        out.swap(gate_.hud);
        return out;
    }
    void reset() {
        if (adapter_ && !faulted_) adapter_->reset();
        health_.reset();
        first_.reset();
        saw_first_ = false;
    }
    // kCapFirstPerson, given now: whether the draw just passed to on_event is first-person, and their depth range.
    bool first_person(const AdapterEvent& e) const { return !e.deferred && gives(kCapFirstPerson) && adapter_->first_person_draw(e); }
    bool first_person_depth(float& lo, float& hi) const {
        return gives(kCapFirstPerson) && adapter_->first_person_depth(lo, hi) && lo >= 0 && hi <= 1 && hi > lo;
    }
    // Direct3D 12: the plane to copy and measure - while checked too, not once let go - and a frame's measurement judged.
    bool first_person_plane(PlaneSignal& s) const {
        return adapter_ && !faulted_ && (enabled_ & kCapFirstPerson) && first_.state() != Health::kDetached && adapter_->first_person_plane(s) &&
               (s.source == PlaneSignal::kDepth || (s.source != PlaneSignal::kNone && s.mask != 0));
    }
    std::string first_person_note() const { return adapter_ && !faulted_ ? adapter_->first_person_note() : ""; }
    void first_person_measured(const PlaneMeasure& m) {
        if (adapter_ && !faulted_ && (enabled_ & kCapFirstPerson)) first_.add(adapter_->first_person_measured(m));
    }
    // (E030) Whether draws on `context` may change what the adapter says (GameAdapter::draws_matter); no adapter or faulted:
    // true - the host then passes them on as before, and dispatch drops them.
    bool draws_matter(std::uint64_t context) const { return !adapter_ || faulted_ || adapter_->draws_matter(context); }
    bool needs_target_details() const { return !adapter_ || adapter_->needs_target_details(); }
    // The adapter failed (a fault inside it): let go for the run.
    void detach() {
        faulted_ = true;
        health_.detach();
        first_.detach();
        gate_.hud.clear();
    }
    bool faulted() const { return faulted_; }
    Health::State first_health() const { return first_.state(); }

    bool active() const { return adapter_ != nullptr; }
    GameAdapter* adapter() const { return adapter_.get(); }
    // HUD evidence cannot qualify the other paths. Input and view still
    // require their device, layout, gain and presenter checks in the hooks.
    bool gives(Capability cap) const {
        if (!adapter_ || faulted_ || !(enabled_ & cap)) return false;
        if (cap == kCapFirstPerson) return first_.state() == Health::kHealthy;
        if (cap == kCapInputFeed) return true;
        if (cap == kCapForegroundMouse) return true;  // (the presenter proves it before use - mouse_arbiter.hpp)
        if (cap == kCapDirectCamera) return true;  // (each frame checked as captured, proven by the presenter before use - direct_camera.hpp)
        if (cap == kCapViewTurn) return (enabled_ & kCapInputFeed) != 0;
        return health_.state() == Health::kHealthy;
    }
    const char* name() const { return descriptor_ ? descriptor_->name : nullptr; }
    const AdapterDescriptor* descriptor() const { return descriptor_; }
    std::uint32_t offered() const { return adapter_ ? adapter_->capabilities() : 0; }
    std::uint32_t enabled() const { return enabled_; }
    std::uint32_t started() const { return started_; }  // (switched on when the game started: these can be switched while it runs)
    Health::State health() const { return health_.state(); }

private:
    // The adapter's outputs, dropped unless their capability is given now (on probation, let go or switched off: nothing).
    struct Gate final : Output {
        explicit Gate(const HostCore* h) : host(h) {}
        const HostCore* host;
        std::vector<HudOut> hud;
        void hud_before_d3d11(std::uint64_t context, std::uint64_t picture, HudBefore kind) override {
            if (host && host->gives(kCapHud)) hud.push_back({context, picture, kind});
        }
    };
    std::unique_ptr<GameAdapter> adapter_;
    const AdapterDescriptor* descriptor_ = nullptr;
    std::uint32_t enabled_ = 0, started_ = 0;
    Health health_, first_;
    bool faulted_ = false, saw_first_ = false;
    Registrar* registrar_ = nullptr;
    Gate gate_{this};
};

}  // namespace fw::adapters
