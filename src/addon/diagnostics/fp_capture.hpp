#pragma once
// The first-person probe's container (fp_probe.hpp): copies of planes and buffers recorded onto the game's own Direct3D 12 lists into ONE
// block of system memory (a readback buffer - no video memory), and written to one file with what was noted of each. No ReShade: the
// tests fill one on their own device, tools/analysis/fp_probe_report.py reads it.
//
// File: "FWFP0001", the JSON's length (8 bytes), the JSON {"blobs":[...], <notes>}, then the blobs at their "at" from the JSON's end,
// rows packed.
#include <cstdint>
#include <d3d12.h>
#include <mutex>
#include <string>
#include <vector>
#include <wrl/client.h>

namespace fw {

class FpCapture {
public:
    ~FpCapture() { release(); }
    bool begin(ID3D12Device* device, std::uint64_t budget_bytes);
    void release();
    bool active() const { return buffer_ != nullptr; }

    // Records the copy (a direct list, no render pass open). state: the resource's on that list; with COPY_SOURCE in it nothing but the
    // copy itself is recorded, else that subresource goes there and back. reserve: bytes to leave for later. -1: not taken (`refused`).
    int texture(const std::string& what, ID3D12Resource* source, UINT subresource, D3D12_RESOURCE_STATES state, ID3D12GraphicsCommandList* list,
                std::uint64_t frame, std::uint64_t reserve = 0);
    int bytes_of(const std::string& what, ID3D12Resource* source, UINT64 offset, UINT64 bytes, D3D12_RESOURCE_STATES state, ID3D12GraphicsCommandList* list,
                 std::uint64_t frame);
    // Pixels a draw lets through: begin before it, end before whatever follows it on the same list.
    int query_begin(ID3D12GraphicsCommandList* list);
    void query_end(ID3D12GraphicsCommandList* list, int query);
    void resolve_queries(ID3D12GraphicsCommandList* list);  // (every list above handed to the GPU before this one)

    // Once the GPU is done with all of it. notes: JSON members, without braces.
    bool write(const std::wstring& path, const std::string& notes);
    std::uint64_t used() const { return used_; }
    std::uint32_t refused() const { return refused_; }

private:
    struct Blob {
        std::string what;
        std::uint64_t source, frame, at, row_pitch, row_bytes;
        std::uint32_t format, sub, w, h, rows, state;
    };
    std::uint64_t place(std::uint64_t bytes, std::uint64_t align, std::uint64_t reserve);  // (~0: no room)
    std::mutex mutex_;
    Microsoft::WRL::ComPtr<ID3D12Device> device_;
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer_;
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> queries_;
    std::uint64_t budget_ = 0, used_ = 0, queries_at_ = ~0ull;
    std::uint32_t next_query_ = 0, refused_ = 0;
    std::vector<Blob> blobs_;
};

}  // namespace fw
