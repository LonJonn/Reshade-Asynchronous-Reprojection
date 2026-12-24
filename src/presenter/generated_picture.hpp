#pragma once
// E070: what the warp needs to know of a picture the game's frame generation made between two frames.
//
// Such a picture comes alone: no depth, no outline of the hands, and with the HUD drawn in. All of that is known of the real frame after it,
// and what is at p there was at p + back * motion(p) in the made one (measured in S.T.A.L.K.E.R. 2: the scenery and the weapon both lie
// half way at 2x, to a hundredth). So the real frame's depth and the hands' outline are moved back that far, and the HUD - which frame
// generation leaves standing where the real frame has it - is taken out by the real frame's own HUD layer.
#include <cstdint>
#include <d3d12.h>
#include <functional>
#include <string>
#include <wrl/client.h>

namespace fw {

class GeneratedPicture {
public:
    struct Frame {  // all in D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE; all but `picture` the real frame's
        ID3D12Resource* picture = nullptr;                    // the made one, with the HUD
        ID3D12Resource *hudless = nullptr, *ui = nullptr;     // the same size; ui premultiplied
        ID3D12Resource *depth = nullptr, *motion = nullptr;   // R32_FLOAT, R16G16_FLOAT
        ID3D12Resource* cover = nullptr;                      // R8_UNORM, the hands' coverage, the picture's size. nullptr: none held
        std::uint32_t depth_rect[4] = {};                     // the frame's area in depth and motion: x, y, w, h
        float motion_scale[2] = {};                           // motion * scale: to the frame before, in shares of the picture
        float back = 0.5f;                                    // how far the made picture is on the way to the frame before
        bool depth_inverted = true;
    };
    using Compile = std::function<Microsoft::WRL::ComPtr<ID3DBlob>(const char* entry, std::string& error)>;
    using Retire = std::function<void(Microsoft::WRL::ComPtr<ID3D12Resource>&)>;

    bool run(ID3D12Device* device, ID3D12GraphicsCommandList* list, const Frame& f, const Compile& compile, const Retire& retire);
    // The made picture's, in NON_PIXEL_SHADER_RESOURCE.
    ID3D12Resource* hudless() const { return hudless_.Get(); }
    ID3D12Resource* tiles() const { return tiles_.Get(); }  // (for captures)
    ID3D12Resource* spread() const { return spread_.Get(); }
    ID3D12Resource* depth() const { return depth_.Get(); }
    ID3D12Resource* cover() const { return has_cover_ ? cover_.Get() : nullptr; }
    void release(const Retire& retire);
    bool allocated() const { return hudless_ != nullptr; }
    const std::string& note() const { return note_; }
    static const char* shaders();  // (all entry points cs_5_1)

private:
    using Texture = Microsoft::WRL::ComPtr<ID3D12Resource>;
    static constexpr unsigned kPasses = 4, kTables = 4, kSrvs = 9, kUavs = 6;
    bool pipelines(ID3D12Device* device, const Compile& compile);
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso_[kPasses];
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap_;
    Texture tiles_, spread_, offset_, depth_, hudless_, cover_;
    unsigned table_ = 0;
    bool failed_ = false, has_cover_ = false;
    std::string note_;
};

}  // namespace fw
