#include "addon/overlay_watch.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace fw {
namespace {
// (one name for the formats that hold the same bits)
DXGI_FORMAT layout(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        default: return f;
    }
}
UINT bytes_per_pixel(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM: return 4;
        case DXGI_FORMAT_R16G16B16A16_FLOAT: return 8;
        default: return 0;  // (not compared)
    }
}
}  // namespace

bool OverlayWatch::ensure(ID3D12Device* device, const D3D12_RESOURCE_DESC& d) {
    if (buffer_ && width_ == d.Width && height_ == d.Height && format_ == layout(d.Format)) return true;
    const UINT bytes = bytes_per_pixel(layout(d.Format));
    if (!bytes || d.SampleDesc.Count != 1 || d.Height < kRows) return false;
    // (the one before may still be written by the GPU: kept until it changes twice more)
    old_[1] = std::move(old_[0]);
    old_[0] = std::move(buffer_);
    mapped_ = nullptr;
    pause();
    matched_ = judged_ = 0;
    width_ = static_cast<UINT>(d.Width); height_ = d.Height; format_ = layout(d.Format);
    pitch_ = (width_ * bytes + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~UINT(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
    stride_ = (pitch_ * kRows + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) & ~UINT(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1);
    D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Height = 1;
    bd.Width = UINT64(stride_) * kPrints + kPrints * sizeof(std::uint32_t);  // (the numbers behind the prints)
    bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    void* mapped = nullptr;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&buffer_))) ||
        FAILED(buffer_->Map(0, nullptr, &mapped))) { buffer_.Reset(); return false; }
    mapped_ = static_cast<const std::uint8_t*>(mapped);
    return true;
}

void OverlayWatch::add(ID3D12Device* device, ID3D12GraphicsCommandList* list, ID3D12Resource* picture, bool presented) {
    if (!device || !list || !picture) return;
    const auto d = picture->GetDesc();
    // (a picture handed over in another size or format than the presented ones: not comparable)
    if (presented ? !ensure(device, d) : (!buffer_ || d.Width != width_ || d.Height != height_ || layout(d.Format) != format_)) return;
    if (waiting_.size() >= kPrints - 2) return;  // (the GPU is far behind)
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList2> list2;
    if (FAILED(list->QueryInterface(IID_PPV_ARGS(&list2)))) return;
    const std::uint32_t mark = next_++;
    const UINT at = mark % kPrints;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    // (PRESENT and COMMON are the same state)
    b.Transition = {picture, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE};
    list->ResourceBarrier(1, &b);
    D3D12_TEXTURE_COPY_LOCATION dst{buffer_.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
    dst.PlacedFootprint = {UINT64(stride_) * at, {format_, width_, kRows, 1, pitch_}};
    D3D12_TEXTURE_COPY_LOCATION src{picture, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    src.SubresourceIndex = 0;
    for (UINT i = 0; i < kRows; ++i) {
        const UINT y = (2 * i + 1) * height_ / (2 * kRows);
        const D3D12_BOX row{0, y, 0, width_, y + 1, 1};
        list->CopyTextureRegion(&dst, 0, i, 0, &src, &row);
    }
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    list->ResourceBarrier(1, &b);
    const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER done{buffer_->GetGPUVirtualAddress() + UINT64(stride_) * kPrints + at * sizeof(std::uint32_t), mark};
    const D3D12_WRITEBUFFERIMMEDIATE_MODE mode = D3D12_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT;  // (after the copies)
    list2->WriteBufferImmediate(1, &done, &mode);
    waiting_.push_back({mark, presented});
}

void OverlayWatch::read(UINT at, Points& into) const {
    into.clear();
    into.reserve(std::size_t(kRows) * (width_ / kStep + 1));
    for (UINT r = 0; r < kRows; ++r) {
        const std::uint8_t* row = mapped_ + std::size_t(stride_) * at + std::size_t(pitch_) * r;
        for (UINT x = (r * 3) % kStep; x < width_; x += kStep) {
            if (format_ == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                std::uint16_t h[4];
                std::memcpy(h, row + x * 8, 8);
                // (a half's bits grow with its value: a step here is a fixed ratio, under 1%; below zero is zero)
                auto v = [](std::uint16_t q) { return std::uint16_t(q & 0x8000 ? 0 : q >> 3); };
                into.push_back({v(h[0]), v(h[1]), v(h[2])});
            } else {
                std::uint32_t p;
                std::memcpy(&p, row + x * 4, 4);
                if (format_ == DXGI_FORMAT_R10G10B10A2_UNORM) into.push_back({std::uint16_t(p & 1023), std::uint16_t(p >> 10 & 1023), std::uint16_t(p >> 20 & 1023)});
                else into.push_back({std::uint16_t((p & 255) * 4), std::uint16_t((p >> 8 & 255) * 4), std::uint16_t((p >> 16 & 255) * 4)});
            }
        }
    }
}

bool OverlayWatch::judge() {
    if (!mapped_) return false;
    while (!waiting_.empty()) {
        const Print p = waiting_.front();
        const UINT at = p.mark % kPrints;
        const auto* mark = reinterpret_cast<const volatile std::uint32_t*>(mapped_ + std::size_t(stride_) * kPrints) + at;
        if (*mark != p.mark) break;  // (in the order of the presents' queue: nor are the ones after it)
        waiting_.pop_front();
        auto& kept = p.presented ? presented_ : pictures_;
        Points points;
        if (kept.size() >= (p.presented ? std::size_t(kLater) + 1 : kPictures)) { points = std::move(kept.front()); kept.pop_front(); }
        read(at, points);
        kept.push_back(std::move(points));
        if (!p.presented || presented_.size() <= std::size_t(kLater) || pictures_.empty()) continue;
        // The present of kLater ago against every picture handed over around it: the share of the screen the nearest one has otherwise.
        const Points& shown = presented_.front();
        const std::size_t n = shown.size(), enough = std::size_t(float(n) * kShare);
        std::size_t least = n;
        for (auto it = pictures_.rbegin(); it != pictures_.rend() && least > enough; ++it) {
            std::size_t off = 0;
            for (std::size_t i = 0; i < n && off < least; ++i) {
                const auto &a = shown[i], &c = (*it)[i];
                off += std::abs(a[0] - c[0]) > 10 || std::abs(a[1] - c[1]) > 10 || std::abs(a[2] - c[2]) > 10;  // (of 1023)
            }
            least = std::min(least, off);
        }
        share_ = float(least) / float(n);
        ++judged_;
        if (least <= enough) { over_ = 0; ++clear_; if (matched_ < kTrust) ++matched_; }
        else if (trusted()) ++over_;
        // (with something drawn over, no present is like a picture handed over: a few that are, in a row or not, and it is gone)
        if (over_ >= kInARow) { drawn_ = true; clear_ = 0; }
        if (clear_ >= kInARow) drawn_ = false;
    }
    return drawn_;
}

void OverlayWatch::pause() {
    waiting_.clear(); presented_.clear(); pictures_.clear();
    over_ = clear_ = 0;
    drawn_ = false;
}

void OverlayWatch::release() {
    pause();
    buffer_.Reset(); old_[0].Reset(); old_[1].Reset();
    mapped_ = nullptr;
    width_ = height_ = 0;
    matched_ = judged_ = 0;
}

}  // namespace fw
