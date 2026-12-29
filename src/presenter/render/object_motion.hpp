#pragma once
// E077: things that move by themselves (people, vehicles, thrown things) carried on between the game's frames.
//
// The warp turns the view at every refresh, but what moves in the scene by itself stands still until the next game frame. Its own motion
// is known: the game's motion vector less what the camera explains. So before Latewarp, each refresh, the picture and the depth it is given
// have those things moved on along that motion by the time since the frame came. What they leave behind shows the scenery next to it.
//
// Only motion that is sure: past the camera's own error, the same all around the pixel and the same as a game frame ago. Anything else
// stays where the game drew it, as without this. The first-person hands are never touched.
// find() once a game frame, carry() once a refresh. While nothing moves carry() does nothing. Works on copies.
#include <algorithm>
#include <cstdint>
#include <d3d12.h>
#include <deque>
#include <functional>
#include <string>
#include <wrl/client.h>

namespace fw {

// How far on the things of the newest game frame are to be shown: 0 where the game drew them, 1 a whole game frame's motion further.
// Counted from the youngest a frame has lately been at a refresh, so what is carried on is only what the display is ahead of the game
// by its rate, not the game's whole latency (which would overshoot by as much at every stop).
class ObjectClock {
public:
    // `t`: the refresh; `frame`: the shown game frame's time; `interval`: from the game frame before to it (s).
    double at(double t, double frame, double interval) {
        const double age = t - frame;
        if (!(interval > 0.001 && interval < 0.1) || !(age > -0.1 && age < 0.5)) return 0;
        if (frame != frame_) { frame_ = frame; ages_.push_back({t, age}); }
        else if (!ages_.empty()) ages_.back().age = std::min(ages_.back().age, age);
        while (ages_.size() > 1 && ages_.front().t < t - 0.5) ages_.pop_front();
        double least = age;
        for (const auto& a : ages_) least = std::min(least, a.age);
        return std::clamp((age - least) / interval, 0.0, 1.0);
    }
    void reset() { ages_.clear(); frame_ = 0; }
private:
    struct Age { double t, age; };
    std::deque<Age> ages_;
    double frame_ = 0;
};

class ObjectMotion {
public:
    struct Frame {  // all in D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
        ID3D12Resource* hudless = nullptr;    // the picture without the HUD
        ID3D12Resource* frame = nullptr;      // ...and with it, the same size and format (Latewarp shows it as it is where the view hardly turns)
        ID3D12Resource* depth = nullptr;      // R32_FLOAT
        ID3D12Resource* motion = nullptr;     // the game's vectors, towards the frame before
        ID3D12Resource* cover = nullptr;      // R8_UNORM, the hands' coverage, the picture's size
        std::uint32_t depth_rect[4] = {};     // the frame's area in the depth and the vectors: x, y, w, h
        float clip_to_prev[16] = {};          // row vectors
        float mv_scale[2] = {};               // game vector -> uv
        float interval_ratio = 1;             // this frame's time over the one before's
        bool depth_inverted = true;
        bool cut = false;                     // nothing of the frame before may be used
    };
    using Compile = std::function<Microsoft::WRL::ComPtr<ID3DBlob>(const char* entry, std::string& error)>;
    using Retire = std::function<void(Microsoft::WRL::ComPtr<ID3D12Resource>&)>;

    // Prepares only the pipelines and descriptor heap (no textures or GPU submissions).
    bool prepare(ID3D12Device* device, const Compile& compile);
    // Records the search for what moves in this frame. false: not done (note() says why).
    bool find(ID3D12Device* device, ID3D12GraphicsCommandList* list, const Frame& f, const Compile& compile, const Retire& retire);
    // Records the things moved on by `t` game frames. false: nothing to move, the frame's own textures are to be used.
    bool carry(ID3D12GraphicsCommandList* list, float t);
    ID3D12Resource* hudless() const { return shown_.Get(); }  // (in NON_PIXEL_SHADER_RESOURCE)
    ID3D12Resource* frame() const { return framed_.Get(); }
    ID3D12Resource* depth() const { return depth_.Get(); }
    void forget() { found_ = have_ = false; }
    void release(const Retire& retire);   // the textures given back
    bool allocated() const { return claim_ != nullptr; }
    std::uint32_t moving() const { return moving_; }  // depth pixels found moving, a few frames ago
    const std::string& note() const { return note_; }
    static const char* shaders();         // (all entry points cs_5_1)

private:
    using Texture = Microsoft::WRL::ComPtr<ID3D12Resource>;
    bool pipelines(ID3D12Device* device, const Compile& compile);
    bool textures(ID3D12Device* device, const Frame& f, const Retire& retire);
    void bind(ID3D12GraphicsCommandList* list);
    struct Constants {
        float to_prev[16];
        std::uint32_t size[2], tiles[2], ext[4];
        float mv_scale[2];
        float t, ratio;
        std::uint32_t flags, unused[3];
    };
    static_assert(sizeof(Constants) == 32 * 4);

    static constexpr unsigned kPasses = 12, kTables = 4, kSrvs = 6, kUavs = 12, kViews = kSrvs + kUavs, kStay = 30;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12CommandSignature> indirect_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso_[kPasses];
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap_;
    Texture own_[2], sure_, claim_, touched_, shown_, framed_, depth_, busy_, count_, movers_, touched_list_, args_, look_, readback_;
    const volatile std::uint32_t* seen_ = nullptr;
    Constants k_{};
    unsigned now_ = 0, table_ = 0, stay_ = 0;
    std::uint32_t moving_ = 0;
    bool have_ = false, found_ = false, copied_ = false, dirty_ = false, failed_ = false;
    std::string note_, pipeline_note_;
};

}  // namespace fw
