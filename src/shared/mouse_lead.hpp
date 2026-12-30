#pragma once
// E140, a trial, off by default: the view turned ahead in a game without an adapter, by handing the game its mouse early. At each of its own
// mouse reads the game is given the forecast movement (shared/input_feed.hpp, view_target) beside the hand's; what the forecast no longer holds
// is taken back at later reads. The game then draws, culls and places the hands for the view that will be shown, and its real aim runs ahead
// of the hand by what is lent. With the trial off nothing the game reads is changed (addon/camera/mouse_lead.hpp).
//
// The books: one whole number an axis, what the game was given beyond the hand. A read moves it to the rounded forecast and nothing else
// touches it, so no error can add up: when nothing is lent, the game's total is the hand's, to the count.
//
// A named mapping of its own, as the foreground mouse's (shared/foreground_mouse.hpp): made once by the add-on, never released while the process
// lives. It holds the setting, every read that gave or took (the presenter needs to know the aim from the drawn camera), and the presenter's
// word on whether to lend.
#include "shared/input_feed.hpp"
#include <cstdint>
#include <string>

namespace fw::mouselead {

constexpr std::uint32_t kMagic = 0x4C4D5746;  // 'FWML'
constexpr std::uint32_t kVersion = 2;
// How far ahead is lent until it is learned (presenter/input/lead_strength.hpp) or set by hand, ms.
constexpr float kMostAheadMs = 13, kMostAheadLimit = 45;
constexpr int kRing = 4096;                   // (an 8 kHz mouse: 0.5 s)
constexpr double kMostRadians = 5.0 * 3.14159265358979 / 180.0;  // the most lent: it bounds what a zoom in between can leave in the aim
constexpr double kButtonRest = 0.25;          // s after a mouse button: a zoom or a shot it started is still going on
constexpr double kLeast = 1.5;                // counts: less is not lent (a slow, careful aim stays the hand's)

inline std::wstring map_name(DWORD pid) { return L"Local\\LARRMouseLead_" + std::to_wstring(pid); }

// Whether movement is lent, else why not. The first that holds is said.
enum Reason : LONG {
    kOn = 0, kOff, kAntiCheat, kAdapterTurns, kAdapterTells, kHookFailed, kNoRead, kTwoWays, kAbsolute, kNotTaken,
    kMenu, kNotFront, kNoPresenter, kNotFollowing, kLearning, kGenerated, kButton,
};
inline const char* reason_text(LONG r) {
    switch (r) {
        case kOn: return "in use";
        case kOff: return "off";
        case kAntiCheat: return "an anti-cheat is loaded in this game: it stays off";
        case kAdapterTurns: return "the adapter's own \"Turn the view ahead of the game\" is on and wins (Adapter tab)";
        case kAdapterTells: return "this game's adapter reads the aim itself: only without the adapter (Adapter tab)";
        case kHookFailed: return "the game's mouse reads could not be reached";
        case kNoRead: return "the game reads its mouse in a way this cannot use (the pointer's position, or window messages)";
        case kTwoWays: return "the game reads its mouse in two ways at once";
        case kAbsolute: return "the mouse sends positions, not movement (a tablet, a remote desktop)";
        case kNotTaken: return "the game did not take the movement back in time";
        case kMenu: return "the ReShade menu is open";
        case kNotFront: return "the game is not in front";
        case kNoPresenter: return "LARR is not showing its picture";
        case kNotFollowing: return "the camera does not follow the mouse now (a menu, a free cursor)";
        case kLearning: return "still learning how far the mouse turns the camera: look around";
        case kGenerated: return "the game's frame generation is on";
        case kButton: return "a mouse button is or was just held";
        default: return "?";
    }
}
enum Kind : LONG { kKindNone, kKindMessages, kKindBuffer, kKindDirectInput };
inline const char* kind_text(LONG k) {
    switch (k) {
        case kKindMessages: return "raw input, message by message";
        case kKindBuffer: return "raw input, buffered";
        case kKindDirectInput: return "DirectInput 8";
        default: return "not seen yet";
    }
}

// One of the game's reads: what it had been given of the hand's movement by then, all in all, and what it held beyond that.
struct Entry { std::int64_t qpc; std::int64_t hand[2]; std::int32_t lent[2]; };

struct Channel {
    std::uint32_t magic, version;
    // --- the panel's setting ---
    volatile LONG wanted;       // 1: on
    float most_ms;              // how far ahead is lent at most (0: as learned)
    // --- the add-on's half ---
    volatile LONG state, kind;  // Reason, Kind
    volatile LONG64 written;    // (the entry first, then the count)
    Entry ring[kRing];
    volatile LONG64 given[2], taken[2];  // counts lent and taken back since start
    volatile LONG64 own_reports;         // reports of the add-on's own, to take movement back from a game that reads only when the mouse moves
    volatile LONG64 at_buttons;          // times something was taken back for a button
    // --- the presenter's half ---
    volatile LONG reason;       // Reason: what it knows against it (kOn: nothing)
    float per_count[2];         // radians the aim turns by per count (0: not known: that axis is not lent)
    volatile LONG64 published_qpc;
    volatile float learned_ms;  // how far ahead suits this player (0: not known yet)
};
inline float most_ahead(const Channel& c) {
    const float set = c.most_ms, learned = c.learned_ms;
    return std::isfinite(set) && set > 0 ? set : std::isfinite(learned) && learned > 0 ? std::min(learned, kMostAheadLimit) : kMostAheadMs;
}

// The mouse's buttons, from the game's own reads and Windows' own state of them (async: whether any is held; -1: not asked).
class Buttons {
public:
    // down, up: the buttons pressed and let go in this read, or as they are. true: one is held, or was within kButtonRest.
    bool add(std::int64_t now, std::int64_t freq, unsigned down, unsigned up, int async) {
        if (down & ~held_) pressed_ = now;
        const bool event = (down & ~held_) || (up & held_);
        held_ = (held_ | down) & ~up;
        // (a release that never came: the game lost the focus meanwhile)
        if (async == 0 && held_ && double(now - pressed_) > 0.05 * double(freq)) held_ = 0;
        if (event || held_ || async > 0) { last_ = now; any_ = true; }
        return any_ && double(now - last_) < kButtonRest * double(freq);
    }
private:
    unsigned held_ = 0;
    std::int64_t last_ = 0, pressed_ = 0;
    bool any_ = false;
};

struct Moment {
    std::int64_t now, freq;
    LONG refused;   // the add-on's own reason against it (kOn: none)
    bool front, button;
};
// What the game should hold beyond the hand at this read, whole counts; why nothing, if so.
inline LONG wanted(const Channel& c, const PredictFeed& f, const Settings& s, bool overlay, const Moment& m, long out[2]) {
    out[0] = out[1] = 0;
    if (!c.wanted) return kOff;
    if (m.refused != kOn) return m.refused;
    if (overlay) return kMenu;
    if (!m.front) return kNotFront;
    if (!s.enabled || m.freq <= 0 || m.now - c.published_qpc > m.freq / 10 || m.now - f.published_qpc > m.freq / 10) return kNoPresenter;
    if (const LONG r = c.reason; r != kOn) return r;
    if (!f.ok) return f.reason == kFeedNotFollowing ? kNotFollowing : kNoPresenter;
    if (m.button) return kButton;
    Settings mine = s;
    mine.predict_camera = kCameraPredict;
    mine.predict_strength = 1;
    // (as far as the shown camera runs ahead, and no further than asked for: the aim's error grows with it)
    mine.predict_horizon_ms = std::min({f.ahead_ms, kEngineAheadMs, most_ahead(c)});
    if (!(mine.predict_horizon_ms > 0)) return kOn;  // (0 would mean: by itself)
    const double unread[2] = {0, 0};  // (this read takes all there is)
    double target[2];
    LONG why = 0;
    if (!fw::view_target(f, mine, false, true, m.now, m.now, m.freq, unread, target, why, nullptr, true) || why != kFeedOn) return kNoPresenter;
    for (int a = 0; a < 2; ++a) {
        const double per = std::fabs(double(c.per_count[a]));
        if (!(per > 1e-7) || !(per < 0.05)) { if (a == 0) { out[0] = out[1] = 0; return kLearning; } continue; }
        const double most = kMostRadians / per, t = std::clamp(target[a], -most, most);
        out[a] = std::fabs(t) < kLeast ? 0 : long(std::lround(t));
    }
    return kOn;
}

// What the game was lent. One writer at a time (the add-on's lock).
class Books {
public:
    // The change that brings a read to `target`.
    void plan(const long target[2], long out[2]) const { for (int a = 0; a < 2; ++a) out[a] = target[a] - lent_[a]; }
    // A read as it was handed over: the hand's movement in it and what was really put in beside it.
    void handed(Channel& c, std::int64_t now, long x, long y, long dx, long dy) {
        const long hand[2] = {x, y}, put[2] = {dx, dy};
        for (int a = 0; a < 2; ++a) {
            hand_[a] += hand[a];
            // (towards the hand is taken back, away from it given; through it both)
            const long from = lent_[a], to = from + put[a];
            const long back = from > 0 ? from - std::clamp(to, 0L, from) : std::clamp(to, from, 0L) - from;
            c.taken[a] = c.taken[a] + back;
            c.given[a] = c.given[a] + (std::labs(put[a]) - back);
            lent_[a] = to;
        }
        if (!(x | y | dx | dy)) return;
        const LONG64 n = c.written;
        c.ring[n % kRing] = {now, {hand_[0], hand_[1]}, {std::int32_t(lent_[0]), std::int32_t(lent_[1])}};
        InterlockedExchange64(&c.written, n + 1);
    }
    long lent(int a) const { return lent_[a]; }
    bool settled() const { return !lent_[0] && !lent_[1]; }
private:
    long lent_[2] = {};
    std::int64_t hand_[2] = {};
};

// The known anti-cheats, by the names of the modules they load into a game's process (lower case).
inline bool anti_cheat(const wchar_t* module) {
    static const wchar_t* const kStarts[] = {L"easyanticheat", L"beclient", L"beservice", L"battleye", L"vgk", L"vgrl", L"npggnt", L"gameguard", L"x3.xem", L"x3_x64", L"xigncode",
        L"ace-", L"tersafe", L"tprt", L"mhyp", L"faceit", L"esea", L"pbcl", L"pbag", L"pbsv", L"equ8", L"blackcipher", L"blackcall", L"ehsvc", L"randgrid"};
    std::wstring name(module);
    for (wchar_t& ch : name) if (ch >= L'A' && ch <= L'Z') ch = wchar_t(ch - L'A' + L'a');
    for (const wchar_t* s : kStarts) if (name.rfind(s, 0) == 0) return true;
    return name.find(L"anticheat") != std::wstring::npos || name.find(L"anti-cheat") != std::wstring::npos;
}

}  // namespace fw::mouselead
