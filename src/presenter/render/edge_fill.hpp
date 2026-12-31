#pragma once
// E148: the screen's edges in a turn. The warp turns the game's frame to the newest view, and on the side turned to the frame has nothing:
// Latewarp shows the frame there as it stood, unturned - what is at the edge twice, with a hard line between. What really is there nobody has
// seen yet in a turn that goes on (E134: memory helps only turning back). So after Latewarp the picture beside such a strip is stretched over
// it: nothing twice, no line, and what runs towards the edge runs on to it. The stretch starts at nothing 1.5 strips inside the picture.
//
// The picture is taken from the frame the warp was given, without its HUD and hands, and these are laid over it again where they stand.
// Works in any game: by the camera's turn alone, or with the depth where there is one.
#include <cstdint>
#include <d3d12.h>
#include <functional>
#include <string>
#include <wrl/client.h>

namespace fw {

class EdgeFill {
public:
    struct Frame {  // all in D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, but for the output
        ID3D12Resource* scene = nullptr;   // the picture the warp turned, without the HUD where that is known
        ID3D12Resource* ui = nullptr;      // what it laid over it, unturned; the same size. May be null
        bool premultiplied = false;
        ID3D12Resource* mask = nullptr;    // what it left where it was (non-zero); the picture's size. May be null: that is left alone here too
        ID3D12Resource* depth = nullptr;   // R32_FLOAT. May be null
        std::uint32_t depth_rect[4] = {};  // the frame's area in it: x, y, w, h
        bool depth_inverted = true;
        ID3D12Resource* output = nullptr;  // the warped picture, in D3D12_RESOURCE_STATE_UNORDERED_ACCESS
        float to_frame[16] = {};           // the shown view's clip space -> the frame's (row vectors)
    };
    using Compile = std::function<Microsoft::WRL::ComPtr<ID3DBlob>(const char* entry, std::string& error)>;

    bool prepare(ID3D12Device* device, const Compile& compile);  // (its pipeline; no textures of its own)
    // Records it. false: no strip, or not possible (note() says why). The list's descriptor heap and pipeline are its own afterwards.
    bool draw(ID3D12Device* device, ID3D12GraphicsCommandList* list, const Frame& f, const Compile& compile);
    const std::string& note() const { return note_; }
    static const char* shaders();

    static constexpr double kBand = 1.5;   // strips inside the picture that are stretched with it
    static constexpr double kMost = 0.4;   // of the picture's width or height: a wider strip is left as it is (a jump, not a turn)
    // How far (pixels, from left, right, top, bottom) the strip and the stretched band reach in at most; all 0: no strip.
    static void bands(const float to_frame[16], bool depth_inverted, double w, double h, std::uint32_t out[4]);
    // Frame::to_frame from the two views (world to view, the shown one's and the frame's) and the frame's projection. false: not to be had.
    static bool between(const float shown_view[16], const float frame_view[16], const float projection[16], float out[16]);

private:
    static constexpr unsigned kTables = 8, kSrvs = 4, kViews = kSrvs + 1;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap_;
    unsigned table_ = 0;
    bool failed_ = false;
    std::string note_;
};

}  // namespace fw
