#pragma once
// E118: the parts of the HUD that sit on things in the world - an interaction dot, a prompt, a name over a head - turn with the scenery.
//
// The HUD layer is held still while the picture under it turns. Right for a health bar, wrong for a mark on a door: the game puts it on the
// door once a game frame, so between those it stays behind and then jumps. Found by how they move: once a game frame, in tiles of 32 px, the
// HUD layer is compared with the one before - as it was there, and as it was where the scenery now there came from. A tile that fits the
// second and not the first, twice, is such a mark. It is taken out of the layer and laid on the picture the warp turns.
// With the view turned ahead (CameraUpdate) the game draws its HUD for the unturned view: the mark is put where its object is.
//
// Works in place on the picture and the layer Latewarp is given.
#include "shared/protocol.hpp"
#include <cstdint>
#include <d3d12.h>
#include <functional>
#include <string>
#include <wrl/client.h>

namespace fw {

class WorldMarks {
public:
    struct Frame {  // all in D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
        ID3D12Resource *scene = nullptr, *layer = nullptr;  // written: the picture without the HUD, the layer over it (premultiplied), one size
        ID3D12Resource* hud = nullptr;                      // the frame's own HUD layer, without the hands; may be `layer`
        // E137 (overscan): the HUD is laid on after the warp and `layer` is that HUD alone. The marks leave it altogether, and are laid on the
        // picture with the hands in it too (whole) and on the hands' own layer (hands). Both may be null.
        bool hud_apart = false;
        ID3D12Resource *whole = nullptr, *hands = nullptr;
        ID3D12Resource* depth = nullptr;                    // R32_FLOAT
        ID3D12Resource* cover = nullptr;                    // R8_UNORM, the hands' coverage; may be null
        std::uint32_t depth_rect[4] = {};                   // the frame's area in the depth: x, y, w, h
        float clip_to_prev[16] = {};                        // row vectors
        float scale[2] = {};                                // the projection's: clip x, y per view x / z, y / z
        CameraUpdate update{};                              // (the view the HUD was drawn for, and the one the picture was)
        bool cut = false;                                   // nothing of the frame before may be used
    };
    using Compile = std::function<Microsoft::WRL::ComPtr<ID3DBlob>(const char* entry, std::string& error)>;
    using Retire = std::function<void(Microsoft::WRL::ComPtr<ID3D12Resource>&)>;

    bool prepare(ID3D12Device* device, const Compile& compile);
    bool run(ID3D12Device* device, ID3D12GraphicsCommandList* list, const Frame& f, const Compile& compile, const Retire& retire);
    void forget() { have_ = false; note_.clear(); }
    void release(const Retire& retire);  // (about 21 MB at 3440x1440 in 8 bits)
    bool allocated() const { return lifted_ != nullptr; }
    const std::string& note() const { return note_; }
    static const char* shaders();

    // Pixel -> pixel: where a direction seen at a pixel of view `from` is in view `to` (row vectors, rows padded to 4). Identity where unknown.
    static void turn(const ViewAxes& from, const ViewAxes& to, const float scale[2], double w, double h, float out[12]);

private:
    using Texture = Microsoft::WRL::ComPtr<ID3D12Resource>;
    bool pipelines(ID3D12Device* device, const Compile& compile);
    bool textures(ID3D12Device* device, const Frame& f, const Retire& retire);

    static constexpr unsigned kPasses = 5, kTables = 4, kTableSets = 4, kSrvs = 8, kUavs = 6, kViews = kSrvs + kUavs;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso_[kPasses];
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap_;
    Texture small_[2], votes_[2], marks_, lifted_;
    float was_to_hud_[12] = {};
    unsigned now_ = 0, table_ = 0;
    bool have_ = false, failed_ = false;
    std::string note_, pipeline_note_;
};

}  // namespace fw
