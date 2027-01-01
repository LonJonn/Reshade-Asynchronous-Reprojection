#pragma once
// E049: the scenery behind the first-person hands and weapon, kept from the frames before.
//
// With a no-warp mask Latewarp has a hole where the hands were: turning uncovers a strip beside them that it fills by repeating the strip
// next to it - a pipe drawn twice, loose pixels along the old edge - and it does so anew at every refresh, wider each time, until the
// next game frame starts over. But most of what a turn uncovers went behind the weapon moments ago. So once a game frame, before
// Latewarp: each pixel behind the hands from where the camera's own motion says it was in the frame before (itself filled, so what went
// behind the weapon long ago is still known). The hands go into the UI layer, which Latewarp lays over the turned picture without moving
// it, and the no-warp mask is left only where nothing is known yet: there Latewarp fills as it always did.
// What is remembered is kept in today's light: changed every game frame by what the scenery round the hands did, and by how far off it was
// where it has just come out again (E148). The hands' layer leaves the scenery in their soft edge behind (E057).
//
// The hands reach down to the picture's bottom edge, so what a turn down brings in goes straight behind them: what left the picture there on the way
// up is kept in a few strips, as it left, and comes back from them (E151). What was never in the picture is still Latewarp's to fill.
//
// Works on copies: the frame's own textures stay as they are, and where anything is missing the caller warps as before.
#include <cstdint>
#include <d3d12.h>
#include <functional>
#include <string>
#include <utility>
#include <vector>
#include <wrl/client.h>

namespace fw {

class FillBehind {
public:
    struct Frame {  // all in D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
        ID3D12Resource *hudless = nullptr, *frame = nullptr;  // the picture without and with the HUD, one size and format
        ID3D12Resource* ui = nullptr;                         // premultiplied: frame = hudless * (1 - ui.a) + ui.rgb
        bool own_layer = false;                               // ...or the game's own HUD layer, as it comes (a coverage alone, R8, too): only where
                                                              // it draws and how much it covers is taken from it, its colour from the two pictures
        ID3D12Resource* depth = nullptr;                      // R32_FLOAT
        ID3D12Resource* cover = nullptr;                      // R8_UNORM, the hands' coverage, the picture's size
        bool tight = false;                                   // the coverage ends at the hands' own edge (their draws again, Direct3D 11): the
                                                              // upscaler's smear beyond it is not scenery and is not remembered (E064)
        std::uint32_t depth_rect[4] = {};                     // the frame's area in the depth: x, y, w, h
        float clip_to_prev[16] = {};                          // row vectors
        bool depth_inverted = true;
        bool cut = false;                                     // nothing of the frame before may be used
    };
    // Shader code by entry point (the presenter's built-in pack), and what to do with a texture no longer used while the GPU may still be.
    using Compile = std::function<Microsoft::WRL::ComPtr<ID3DBlob>(const char* entry, std::string& error)>;
    using Retire = std::function<void(Microsoft::WRL::ComPtr<ID3D12Resource>&)>;

    // Prepares only the pipelines and descriptor heap (no full-size textures or GPU submissions).
    bool prepare(ID3D12Device* device, const Compile& compile);
    // Records the fill for this frame. false: not done (note() says why), result() is not of this frame.
    bool run(ID3D12Device* device, ID3D12GraphicsCommandList* list, const Frame& f, const Compile& compile, const Retire& retire);
    // For Latewarp in the frame's own textures' place, in NON_PIXEL_SHADER_RESOURCE.
    ID3D12Resource* hudless() const { return shown_[now_].Get(); }
    ID3D12Resource* ui() const { return ui_.Get(); }
    ID3D12Resource* depth() const { return depth_[now_].Get(); }
    ID3D12Resource* unseen() const { return unseen_[now_].Get(); }  // the no-warp mask that is left (R8, the picture's size)
    void forget() { have_ = false; }      // the next frame starts without a frame before it
    void release(const Retire& retire);   // the textures given back (about 170 MB at 3440x1440)
    bool allocated() const { return colour_[0] != nullptr; }
    const std::string& note() const { return note_; }
    static const char* shaders();         // (all entry points cs_5_1)
    static constexpr unsigned kStrips = 5;
    static constexpr std::uint32_t strip_rows(std::uint32_t height) { return (height + 3) / 4; }
    static constexpr int kStripLife = 300;  // (game frames: things move meanwhile)

private:
    using Texture = Microsoft::WRL::ComPtr<ID3D12Resource>;
    bool pipelines(ID3D12Device* device, const Compile& compile);
    bool textures(ID3D12Device* device, const Frame& f, const Retire& retire);

    struct Strip { bool used = false; int age = 0; double to[16] = {}; };  // (to: the last frame's clip space -> that of the frame it is from)
    int strip_to_keep(const float (&from_prev)[16], const float (&to_prev)[16], bool depth_inverted, UINT height);

    static constexpr unsigned kPasses = 8, kTables = 4, kViews = 25;
    Strip strips_[kStrips];
    std::uint32_t strip_rect_[4] = {};
    Microsoft::WRL::ComPtr<ID3D12Resource> constants_;
    std::uint8_t* mapped_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso_[kPasses];
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap_;
    Texture colour_[2], unseen_[2], hidden_[2], depth_[2], shown_[2], ui_, light_, gain_, grown_, strip_, strip_known_, strip_depth_;
    unsigned now_ = 0, table_ = 0;
    bool have_ = false, failed_ = false;
    std::string note_, pipeline_note_;
};

}  // namespace fw
