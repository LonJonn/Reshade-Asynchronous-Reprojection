#pragma once
// E149: LARR's own picture held against the game's next image, on the GPU (watch only: nothing shown changes, nothing here is read by the warp).
//
// Of every image a small copy of its brightness is kept, with what of it was held still. When the next one comes, that copy is turned to the new
// camera as the warp does it - the scenery with the camera, the held parts still - and compared with it, tile by tile. The same for the other ways
// LARR has: all of it turned, all of it still, turned further, turned less. detect/picture_judge.hpp makes sense of the sums.
// What the turn uncovers has no place in the image before: left out.
#include "presenter/detect/picture_judge.hpp"
#include <cstdint>
#include <d3d12.h>
#include <functional>
#include <string>
#include <vector>
#include <wrl/client.h>

namespace fw {

class PictureWatch {
public:
    static constexpr unsigned kSlots = 3;     // submissions in flight: Renderer::kRing
    static constexpr unsigned kTile = 32;     // small picture pixels
    static constexpr float kFurther = 1.25f, kLess = 0.8f;
    struct Frame {  // all in D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
        ID3D12Resource* picture = nullptr;    // without the HUD where it is known apart
        ID3D12Resource* depth = nullptr;      // R32_FLOAT
        ID3D12Resource* held = nullptr;       // R8_UNORM, the picture's size: what is not turned (none: nothing)
        std::uint32_t depth_rect[4] = {};     // the frame's area in the depth: x, y, w, h
        float clip_to_prev[16] = {};          // row vectors
        bool linear = false;                  // the picture holds linear light
        bool show = false;                    // what was shown and what came are wanted to look at: shown()
        bool cut = false;                     // the image before is no measure: another scene, or one missed between
    };
    using Compile = std::function<Microsoft::WRL::ComPtr<ID3DBlob>(const char* entry, std::string& error)>;
    using Retire = std::function<void(Microsoft::WRL::ComPtr<ID3D12Resource>&)>;

    // Prepares only the pipelines and descriptor heap.
    bool prepare(ID3D12Device* device, const Compile& compile);
    // Records the comparison of this image with the one before, and its copy for the next. slot: the submission's, whose sums read() gives
    // once the GPU is done with it. false with an empty note(): its textures are still being made, one a call (six, and two for the pictures).
    bool run(ID3D12Device* device, ID3D12GraphicsCommandList* list, const Frame& f, unsigned slot, const Compile& compile, const Retire& retire);
    // The sums of `slot`, once: PictureJudge::kValues a tile. nullptr: none were recorded there.
    const std::uint32_t* read(unsigned slot);
    // The two pictures of `slot`, if they were wanted, once: width() * height() pixels as shown, then the new image. r, g, b, and in the high byte
    // 1 held still, 2 the image before had nothing there.
    bool shown(unsigned slot, std::vector<std::uint32_t>& px);
    int width() const { return int(k_.size[0]); }
    int height() const { return int(k_.size[1]); }
    int across() const { return int(k_.tiles[0]); }
    int down() const { return int(k_.tiles[1]); }
    void forget() { have_ = false; }
    void release(const Retire& retire);
    bool allocated() const { return small_[0] != nullptr; }
    const std::string& note() const { return note_; }
    static const char* shaders();             // (all entry points cs_5_1)
    // The small copy is the picture divided by this: near enough the same size at every resolution.
    static std::uint32_t divide(std::uint64_t width) { return width >= 3600 ? 3u : width >= 1600 ? 2u : 1u; }

private:
    using Texture = Microsoft::WRL::ComPtr<ID3D12Resource>;
    bool pipelines(ID3D12Device* device, const Compile& compile);
    bool textures(ID3D12Device* device, const Retire& retire, bool show);
    struct Constants {
        float to_prev[16];
        std::uint32_t size[2], tiles[2], ext[4];
        std::uint32_t flags, turn;            // flags: 1 linear light, 2 something is held. turn: which of four pixels is looked at
        float further, less;
    };
    static_assert(sizeof(Constants) == 28 * 4);
    static constexpr unsigned kPasses = 3, kTables = 4, kSrvs = 7, kUavs = 4, kViews = kSrvs + kUavs;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso_[kPasses];
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap_;
    Texture small_[2], mean_[2], sums_, readback_, show_, show_back_;
    const std::uint32_t* mapped_ = nullptr;
    Constants k_{};
    unsigned now_ = 0, table_ = 0;
    bool pending_[kSlots] = {};
    int show_slot_ = -1;                      // (one at a time)
    bool have_ = false, failed_ = false;
    std::string note_, pipeline_note_;
};

}  // namespace fw
