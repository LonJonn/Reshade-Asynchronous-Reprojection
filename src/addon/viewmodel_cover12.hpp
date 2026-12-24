#pragma once
// The first-person models' coverage on Direct3D 12 (the viewmodel mask), from a value the game itself writes per rendered pixel:
// a stencil value, or bits of one of its G-buffer targets (a game adapter's word - adapters/adapter.hpp PlaneSignal).
//
// Why not the draws again, as on Direct3D 11 (viewmodel_cover.hpp): a D3D12 list's bound state cannot be read back, so a draw
// recorded again needs every bind shadowed and each of the game's pipelines made anew without its outputs; ExecuteIndirect draws
// can carry root arguments in GPU memory as well. A plane copy changes nothing on the game's list but its resource states, which are put back.
//
// How: take() copies the plane on the game's own list where its state is known; measure() reads it at the present with the frame's
// depth and motion (is what it marks near, whole, and carried by the camera?), cover() turns it into R8 coverage in the picture's
// rectangle. The numbers of measure() come back some frames later (poll).
//
// How exact: the mark is one bit per RENDERED pixel, so the edge lies within half a rendered pixel (one screen pixel at DLSS
// Performance), where the Direct3D 11 replay has 8 samples per screen pixel. cover() places it by the frame's jitter where the sign
// is known, and lets the full-resolution picture decide which side of the edge an output pixel is nearer to.
//
// By depth instead (Frame::by_depth, E048): for a game whose own mark is not known yet. No plane is copied; whatever lies nearer than
// near_depth is marked, and only while NOTHING of the same frame lies between it and guard_depth - else the coverage comes out empty,
// which is no mask. It cannot tell a weapon from anything else that near; measure() sorts the near pixels by distance to choose by.
//
// Fail-safe: no whole copy of exactly this frame - nothing is made. No ReShade here (the tests run it on their own device).
#include <cstdint>
#include <d3d12.h>

namespace fw::viewmodel_cover12 {

struct Rect { std::uint32_t x = 0, y = 0, w = 0, h = 0; };

// The game's plane as it is on `list` now (state: the whole resource's), for `frame`. stencil: the resource's stencil plane; else its
// colour, read as raw bits (a format with no such reading: refused). ext: the frame's area in it (w 0: not known here - the depth's, if
// the depth buffer turns out to be of the plane's size). false: the frame has no whole copy.
bool take(std::uint64_t frame, ID3D12Resource* source, D3D12_RESOURCE_STATES state, ID3D12GraphicsCommandList* list, bool stencil, Rect ext);

// Whether `frame` has a whole copy, of this area of a depth buffer of this size.
bool whole(std::uint64_t frame, Rect ext, std::uint32_t depth_w, std::uint32_t depth_h);

struct Mark { std::uint32_t channel = 0, mask = 0, value = 0; };  // (marked: (plane[channel] & mask) == value)
struct Frame {
    std::uint64_t frame = 0;
    ID3D12Resource *depth = nullptr, *motion = nullptr, *picture = nullptr;  // the frame's own copies, in COMMON (motion, picture: may be none)
    Rect depth_ext;                 // the frame's area in the depth (and motion)
    Rect motion_ext;                // the area the motion vectors say they fill (w 0: not said - they must be of the depth's size)
    std::uint32_t out_w = 0, out_h = 0;  // the coverage's size
    Rect picture_rect;              // where in it the rendered image is shown
    float clip_to_prev[16] = {};    // row vectors, as SlotMeta's camera
    float mv_scale[2] = {};         // motion vector -> uv
    float jitter[2] = {};           // render pixels
    int jitter_sign = 0;            // a sample's place in the picture: its pixel centre - sign * jitter (0: not known, not used)
    float near_depth = 0;           // the depth value of the furthest a first-person model reaches
    bool depth_inverted = true;
    Mark mark;
    // With a plane: count the near pixels by distance as well (Measured::bins); and cover only what is marked AND nearer than near_depth, in a
    // frame whose own numbers say that nearly all marks are that near (else the coverage comes out empty).
    bool bins = false, near_only = false;
    bool by_depth = false;          // no plane: marked = nearer than near_depth (0: nothing yet, only measured)...
    float guard_depth = 0;          // ...if at most guard_limit pixels lie between near_depth and this
    std::uint32_t guard_limit = 0, most = 0;  // ...and at most this many are marked
    float margin = 0;               // the coverage reaches this many rendered pixels past the marks (at most 1.25)
    float distance[2] = {};         // (by_depth, bins) a depth value d lies at |distance[0] / (d + distance[1])|, in the camera's units
};
// By distance (by_depth): kBins of them, kBinsPerOctave to a doubling from 1 unit on; what lies beyond is not counted.
constexpr unsigned kBins = 48, kBinsPerOctave = 6;
struct Bin { std::uint32_t pixels = 0, carried = 0, world = 0; };  // (carried, world: as below)
// Both on a list whose bound compute state is nobody's (ReShade's own, at the present).
bool measure(const Frame& f, ID3D12GraphicsCommandList* list);
ID3D12Resource* cover(const Frame& f, ID3D12GraphicsCommandList* list);  // R8_UNORM, in COMMON; nullptr: none

struct Measured {
    std::uint64_t frame = 0;
    std::uint32_t pixels = 0;            // of the frame
    std::uint32_t marked = 0, marked_near = 0, near_all = 0;
    float depth_min = 0, depth_max = 0;  // of the marked near ones
    // where the camera's own motion is past 2 px (only there can the two be told apart):
    std::uint32_t marked_tested = 0, marked_carried = 0, marked_world = 0;  // marked: standing with the camera / moving as the scenery
    std::uint32_t rest_tested = 0, rest_carried = 0;                        // near but not marked: ...standing with the camera (left out)
    bool by_depth = false;  // (bins: filled then, and with Frame::bins)
    Bin bins[kBins] = {};
};
bool poll(Measured& m);  // the next finished one, oldest first

// The native device everything here is made on; nothing works before it is told. Under ReShade never the one a resource's GetDevice gives:
// that is ReShade's proxy, whose descriptor heaps crash the native lists used here (E048, S.T.A.L.K.E.R. 2's first frame).
void set_device(ID3D12Device* device);
void set_timestamp_frequency(std::uint64_t ticks_per_second);
void reset();  // (another device, the game leaving)

struct Stats {
    const char* reason = "";  // why the last frame had none ("": it had)
    bool by_depth = false;    // (the last frame's: Frame::by_depth)
    std::uint32_t taken = 0, covered = 0;   // counting up
    std::uint32_t width = 0, height = 0, plane_w = 0, plane_h = 0;
    float take_ms = 0, measure_ms = 0, cover_ms = 0;  // GPU, medians of the last 120
};
Stats stats();

}  // namespace fw::viewmodel_cover12
