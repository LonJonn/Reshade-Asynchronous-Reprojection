#pragma once
// NVIDIA Latewarp (Reflex 2 Frame Warp, NGX feature Reserved15) on D3D12.
// Matrices are row-major, row-vector, world-to-view / view-to-clip (UE/DirectXMath convention).
#include <d3d12.h>
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

struct NVSDK_NGX_Parameter;
struct NVSDK_NGX_Handle;

namespace fw {

struct Rect2 { std::uint32_t x = 0, y = 0, w = 0, h = 0; };

struct LatewarpInputs {
    // All inputs in D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, output in UNORDERED_ACCESS.
    ID3D12Resource* backbuffer = nullptr;  // final frame incl. HUD
    ID3D12Resource* hudless = nullptr;     // scene without HUD (may equal backbuffer)
    ID3D12Resource* ui = nullptr;          // UI color + alpha (zero when unavailable)
    ID3D12Resource* depth = nullptr;       // R32_FLOAT
    ID3D12Resource* motion = nullptr;      // R16G16_FLOAT (zeros)
    ID3D12Resource* output = nullptr;
    ID3D12Resource* no_warp_mask = nullptr;  // optional: pixels (non-zero) that stay where they are (HUD, first-person weapon)
    Rect2 color_rect, depth_rect, mask_rect;
    bool depth_inverted = true;
    bool ui_premultiplied = false;  // Latewarp.UsePremultiplyUIAlpha (0 default; 1 for premultiplied UI layers)
};

struct LatewarpModuleInfo {
    bool loaded = false;
    std::uint32_t module_count = 0;  // number of nvngx_latewarp.dll modules loaded in this process
    std::filesystem::path path;
    std::array<std::uint16_t, 4> version{};
    std::string version_string;
    std::string sha256;  // uppercase 64-char hex digest of the loaded DLL
};

// Cryptographic / file metadata helpers used to verify the actually loaded Latewarp runtime.
bool sha256_bytes(const void* data, std::size_t size, std::string& hex_out);
bool sha256_file(const std::filesystem::path& path, std::string& hex_out);
bool file_version_info(const std::filesystem::path& path, std::array<std::uint16_t, 4>& version_out, std::string& text_out);

class Latewarp12 {
public:
    using Mat4 = std::array<float, 16>;
    ~Latewarp12();
    bool initialize(ID3D12Device* device, const std::filesystem::path& feature_dir, const std::filesystem::path& log_dir);
    // Records into `list`. `rendered` marks the first evaluation of a new source frame.
    bool evaluate(ID3D12GraphicsCommandList* list, const LatewarpInputs& in, bool rendered, const Mat4& target_view,
                  const Mat4& source_view, const Mat4& projection);
    // Releases the feature; the caller must ensure the GPU is idle.
    void release_feature();
    void shutdown();
    const std::string& status() const { return status_; }
    bool ready() const { return supported_; }
    const std::filesystem::path& feature_dir() const { return feature_dir_; }
    const LatewarpModuleInfo& module_info() const { return module_info_; }
    // Enumerates loaded process modules and inspects nvngx_latewarp.dll directly.
    static LatewarpModuleInfo inspect_loaded_module();

private:
    bool check(int result, const char* what);
    ID3D12Device* device_ = nullptr;
    NVSDK_NGX_Parameter* params_ = nullptr;
    NVSDK_NGX_Handle* feature_ = nullptr;
    std::uint32_t width_ = 0, height_ = 0, frame_id_ = 0;
    bool initialized_ = false, supported_ = false;
    Mat4 target_{}, source_{}, projection_{};
    std::filesystem::path feature_dir_;
    LatewarpModuleInfo module_info_;
    std::string status_ = "not initialized";
};

}  // namespace fw
