// The fourth HUD pattern's steps on one back buffer, draw by draw (ui_layer.cpp): the picture drawn onto it by an overwriting
// draw, then the HUD alpha-blended straight onto it. At the first blended draw after the picture a HUD-less copy of the back
// buffer is taken - the HUD is what differs from it at the present. An overwriting draw after the copy by what drew the picture
// (the picture drawn again: a post-processing pass) gives the copy up for the frame; by anything else it is an opaque part of
// the HUD (Hi-Fi Rush draws one among its blended ones). Used by the Direct3D 11 path, where
// "what drew" is the bound pixel shader - Direct3D 12's own path keeps its pipelines (drawn_back_buffer).
#pragma once
#include <cstdint>
#include <unordered_map>

namespace fw::fourth {

struct State {
    std::uint8_t step = 0;  // 0 nothing yet, 1 the picture drawn, 2 the copy taken, 3 given up
    std::uint64_t picture_by = 0;
};
enum class Act { None, Take, GiveUp };

// overwriting: the draw replaces what is there (no blending); blended: alpha-blended. Other blending (additive, unknown)
// changes nothing.
inline Act step(State& s, bool overwriting, bool blended, std::uint64_t by) {
    if (overwriting) {
        if (s.step == 2) {
            if (by == s.picture_by) { s.step = 3; return Act::GiveUp; }
            return Act::None;
        }
        if (s.step != 3) { s.step = 1; s.picture_by = by; }
        return Act::None;
    }
    if (blended && s.step == 1) { s.step = 2; return Act::Take; }
    return Act::None;
}

// The same with a depth buffer bound all along (E141; X-Ray), a frame at a time. The caller vouches that the depth buffer holds
// no scene of the back buffer's size - else what blends over the picture could be the scene's own glass and smoke. The picture is a draw of a full-screen
// quad or less, whatever blends after it the HUD (additive too: ROMEO's health bar, E117). Used by ui_layer.cpp in any
// Direct3D 11 game, and by the X-Ray adapter, which knows its game.
class AfterPicture {
public:
    static constexpr std::uint32_t kMaxPictureVertices = 6;  // (two triangles, or fewer)
    struct Draw {
        std::uint64_t context = 0, back_buffer = 0, shader = 0;
        std::uint32_t vertices = 0;
        bool blended = false, keeps_opacity = false;
    };
    struct End {
        std::uint64_t context = 0;
        std::uint64_t kept = 0;  // the back buffer whose HUD left its opacity in the alpha (E107)
        std::uint64_t none = 0;  // the back buffer the picture reached with no HUD after it
        bool took = false, gave_up = false;
    };
    // Draws that write no colour (occlusion queries) are not handed in.
    Act draw(const Draw& d) {
        State& s = steps_[d.back_buffer];
        // (after the copy any overwriting draw is judged by its shader, however many vertices it has)
        const bool overwriting = !d.blended && (s.step == 2 || d.vertices <= kMaxPictureVertices);
        if (s.step == 2 && !d.keeps_opacity) now_.kept = 0;
        const Act act = step(s, overwriting, d.blended, d.shader);
        if (s.step == 1 || act == Act::Take) now_.context = d.context;  // (the picture's: what "no HUD" is said with)
        if (act == Act::Take) { now_.took = true; now_.kept = d.keeps_opacity ? d.back_buffer : 0; }
        if (act == Act::GiveUp) now_.gave_up = true;
        return act;
    }
    // "No HUD" only once a copy was kept through a whole frame (E121): a game that never draws one this way is never told so.
    End present() {
        End e = now_;
        if (!e.took || e.gave_up) e.kept = 0;
        if (seen_ && e.context)
            for (const auto& [bb, s] : steps_) if (s.step == 1) e.none = bb;
        if (e.took && !e.gave_up) seen_ = true;
        steps_.clear();
        now_ = End{};
        now_.context = e.context;
        return e;
    }
    bool took() const { return now_.took; }
    void forget(std::uint64_t back_buffer) { steps_.erase(back_buffer); }
    // (E117: what was seen of the game stays over a new swap chain, unless all is to be forgotten)
    void reset(bool all = false) { steps_.clear(); now_ = End{}; if (all) seen_ = false; }

private:
    std::unordered_map<std::uint64_t, State> steps_;  // per back buffer, this frame
    End now_;
    bool seen_ = false;
};

}  // namespace fw::fourth
