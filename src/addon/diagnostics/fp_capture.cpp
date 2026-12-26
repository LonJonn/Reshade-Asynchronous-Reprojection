#include "addon/diagnostics/fp_capture.hpp"
#include <windows.h>
#include <cstdio>
#include <cstring>

namespace fw {
namespace { constexpr UINT kQueries = 16384; }

bool FpCapture::begin(ID3D12Device* device, std::uint64_t budget) {
    release();
    std::lock_guard lock(mutex_);
    D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = budget; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1; d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (!device || FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&buffer_)))) return false;
    const D3D12_QUERY_HEAP_DESC qd{D3D12_QUERY_HEAP_TYPE_OCCLUSION, kQueries, 0};
    if (SUCCEEDED(device->CreateQueryHeap(&qd, IID_PPV_ARGS(&queries_)))) { queries_at_ = 0; used_ = kQueries * 8; }
    device_ = device;
    budget_ = budget;
    return true;
}
void FpCapture::release() {
    std::lock_guard lock(mutex_);
    buffer_.Reset(); queries_.Reset(); device_.Reset();
    blobs_.clear();
    budget_ = used_ = 0;
    queries_at_ = ~0ull;
    next_query_ = refused_ = 0;
}
std::uint64_t FpCapture::place(std::uint64_t bytes, std::uint64_t align, std::uint64_t reserve) {
    const std::uint64_t at = (used_ + align - 1) / align * align;
    if (!buffer_ || at + bytes + reserve > budget_) { ++refused_; return ~0ull; }
    used_ = at + bytes;
    return at;
}

int FpCapture::texture(const std::string& what, ID3D12Resource* source, UINT sub, D3D12_RESOURCE_STATES state, ID3D12GraphicsCommandList* list,
                       std::uint64_t frame, std::uint64_t reserve) {
    if (!source || !list || list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return -1;
    const auto desc = source->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1) return -1;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT rows = 0;
    UINT64 row_bytes = 0, total = 0;
    int index;
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
    {
        std::lock_guard lock(mutex_);
        if (!device_) return -1;
        device_->GetCopyableFootprints(&desc, sub, 1, 0, &fp, &rows, &row_bytes, &total);
        if (total == ~0ull) return -1;
        fp.Offset = place(total, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, reserve);
        if (fp.Offset == ~0ull) return -1;
        buffer = buffer_;
        index = int(blobs_.size());
        blobs_.push_back({what, reinterpret_cast<std::uintptr_t>(source), frame, fp.Offset, fp.Footprint.RowPitch, row_bytes, std::uint32_t(desc.Format), sub,
                          fp.Footprint.Width, fp.Footprint.Height, rows, std::uint32_t(state)});
    }
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {source, sub, state, D3D12_RESOURCE_STATE_COPY_SOURCE};
    const bool change = !(state & D3D12_RESOURCE_STATE_COPY_SOURCE);
    if (change) list->ResourceBarrier(1, &b);
    D3D12_TEXTURE_COPY_LOCATION dst{buffer.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}}, src{source, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    dst.PlacedFootprint = fp;
    src.SubresourceIndex = sub;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    if (change) {
        b.Transition = {source, sub, D3D12_RESOURCE_STATE_COPY_SOURCE, state};
        list->ResourceBarrier(1, &b);
    }
    return index;
}

int FpCapture::bytes_of(const std::string& what, ID3D12Resource* source, UINT64 offset, UINT64 bytes, D3D12_RESOURCE_STATES state, ID3D12GraphicsCommandList* list,
                        std::uint64_t frame) {
    if (!source || !list || list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return -1;
    const auto desc = source->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || offset >= desc.Width) return -1;
    if (bytes > desc.Width - offset) bytes = desc.Width - offset;
    bytes &= ~3ull;
    if (!bytes) return -1;
    std::uint64_t at;
    int index;
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
    {
        std::lock_guard lock(mutex_);
        at = place(bytes, 16, 0);
        if (at == ~0ull) return -1;
        buffer = buffer_;
        index = int(blobs_.size());
        blobs_.push_back({what, reinterpret_cast<std::uintptr_t>(source), frame, at, bytes, bytes, 0, 0, std::uint32_t(bytes), 1, 1, std::uint32_t(state)});
    }
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {source, 0, state, D3D12_RESOURCE_STATE_COPY_SOURCE};
    const bool change = !(state & D3D12_RESOURCE_STATE_COPY_SOURCE);
    if (change) list->ResourceBarrier(1, &b);
    list->CopyBufferRegion(buffer.Get(), at, source, offset, bytes);
    if (change) {
        b.Transition = {source, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, state};
        list->ResourceBarrier(1, &b);
    }
    return index;
}

int FpCapture::query_begin(ID3D12GraphicsCommandList* list) {
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> heap;
    int q;
    {
        std::lock_guard lock(mutex_);
        if (!queries_ || next_query_ >= kQueries || !list || list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return -1;
        heap = queries_;
        q = int(next_query_++);
    }
    list->BeginQuery(heap.Get(), D3D12_QUERY_TYPE_OCCLUSION, UINT(q));
    return q;
}
void FpCapture::query_end(ID3D12GraphicsCommandList* list, int q) {
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> heap;
    {
        std::lock_guard lock(mutex_);
        heap = queries_;
    }
    if (heap && list && q >= 0) list->EndQuery(heap.Get(), D3D12_QUERY_TYPE_OCCLUSION, UINT(q));
}
void FpCapture::resolve_queries(ID3D12GraphicsCommandList* list) {
    std::lock_guard lock(mutex_);
    if (!queries_ || !next_query_ || !list) return;
    list->ResolveQueryData(queries_.Get(), D3D12_QUERY_TYPE_OCCLUSION, 0, next_query_, buffer_.Get(), queries_at_);
    blobs_.push_back({"queries", 0, 0, queries_at_, next_query_ * 8ull, next_query_ * 8ull, 0, 0, next_query_ * 8, 1, 1, 0});
}

bool FpCapture::write(const std::wstring& path, const std::string& notes) {
    std::lock_guard lock(mutex_);
    if (!buffer_) return false;
    std::string json = "{\"blobs\":[";
    std::uint64_t at = 0;
    for (const Blob& b : blobs_) {
        char text[400];
        std::snprintf(text, sizeof(text), "%s{\"what\":\"%s\",\"res\":\"%llx\",\"frame\":%llu,\"format\":%u,\"sub\":%u,\"w\":%u,\"h\":%u,\"state\":%u,\"at\":%llu,\"row\":%llu,\"rows\":%u}",
                      at ? ",\n" : "", b.what.c_str(), static_cast<unsigned long long>(b.source), static_cast<unsigned long long>(b.frame), b.format, b.sub, b.w, b.h,
                      b.state, static_cast<unsigned long long>(at), static_cast<unsigned long long>(b.row_bytes), b.rows);
        json += text;
        at += b.row_bytes * b.rows;
    }
    json += "]" + (notes.empty() ? std::string() : ",\n" + notes) + "}\n";
    void* mapped = nullptr;
    const D3D12_RANGE read{0, SIZE_T(used_)}, none{0, 0};
    if (FAILED(buffer_->Map(0, &read, &mapped))) return false;
    FILE* f = nullptr;
    bool ok = !_wfopen_s(&f, path.c_str(), L"wb") && f;
    if (ok) {
        const std::uint64_t length = json.size();
        ok = std::fwrite("FWFP0001", 1, 8, f) == 8 && std::fwrite(&length, 8, 1, f) == 1 && std::fwrite(json.data(), 1, json.size(), f) == json.size();
        for (const Blob& b : blobs_)
            for (std::uint32_t r = 0; r < b.rows && ok; ++r)
                ok = std::fwrite(static_cast<const char*>(mapped) + b.at + r * b.row_pitch, 1, std::size_t(b.row_bytes), f) == b.row_bytes;
        ok = std::fclose(f) == 0 && ok;
    }
    buffer_->Unmap(0, &none);
    return ok;
}

}  // namespace fw
