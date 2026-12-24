#pragma once
// With the game's frame generation on, its pictures are taken where they are made (Producer::on_generated). What other software draws on
// the game's picture after that - a frame generation mod's menu, another overlay - is not in them, and FrameWarp's window would hide it.
//
// Here: a few rows of every picture the game presents, compared with the same rows of the pictures handed over. While a good part of the
// screen is in none of them, something is drawn over the game (Shared::drawn_over): the presenter lets the game's own picture show.
// Only plain copies on the GPU (no shader, nothing bound on the list); the comparison is on the processor, a few presents later.
#include <d3d12.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <deque>
#include <vector>

namespace fw {

class OverlayWatch {
public:
    static constexpr float kShare = 0.02f;  // (a readout in a corner is well under 1% of the screen, a menu over 5%)
    // The picture presented (state PRESENT) or one handed over (COMMON), its rows copied on `list`.
    void add(ID3D12Device* device, ID3D12GraphicsCommandList* list, ID3D12Resource* picture, bool presented);
    // Once per present: what the GPU has finished, compared. True while something is drawn over.
    bool judge();
    void pause();  // (nothing to compare now: starts afresh, what was learned about these pictures kept)
    void release();
    bool trusted() const { return matched_ >= kTrust; }  // (the presented pictures have been the handed-over ones: a difference means something)
    float share() const { return share_; }               // (of the screen, at the last comparison)
    std::uint32_t judged() const { return judged_; }

private:
    static constexpr UINT kRows = 24, kStep = 8, kPrints = 48;
    static constexpr std::uint32_t kTrust = 30;
    static constexpr int kLater = 4, kInARow = 4;  // (a frame can be handed over a few presents after it was shown)
    static constexpr std::size_t kPictures = 12;
    using Points = std::vector<std::array<std::uint16_t, 3>>;
    struct Print { std::uint32_t mark; bool presented; };
    bool ensure(ID3D12Device* device, const D3D12_RESOURCE_DESC& d);
    void read(UINT at, Points& into) const;
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer_, old_[2];
    const std::uint8_t* mapped_ = nullptr;
    UINT width_ = 0, height_ = 0, pitch_ = 0, stride_ = 0;
    DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
    std::uint32_t next_ = 1;  // (a print's number: its place in the ring, and what the GPU writes behind it once it is there)
    std::deque<Print> waiting_;
    std::deque<Points> presented_, pictures_;
    std::uint32_t matched_ = 0, judged_ = 0;
    int over_ = 0, clear_ = 0;
    bool drawn_ = false;
    float share_ = 0;
};

}  // namespace fw
