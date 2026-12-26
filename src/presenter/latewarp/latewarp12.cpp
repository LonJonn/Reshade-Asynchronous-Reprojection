#include "presenter/latewarp/latewarp12.hpp"
#include "nvsdk_ngx.h"
#include <bcrypt.h>
#include <dxgi1_4.h>
#include <psapi.h>
#include <winver.h>
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <vector>
#include <wrl/client.h>

namespace fw {
namespace {
constexpr unsigned long long kAppId = 231313132;  // same local id as the verified D3D11 probe

std::string bytes_to_hex(const std::uint8_t* bytes, std::size_t n) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(n * 2);
    for (std::size_t i = 0; i < n; ++i) {
        out.push_back(kHex[(bytes[i] >> 4) & 0xFu]);
        out.push_back(kHex[bytes[i] & 0xFu]);
    }
    return out;
}
}

bool sha256_bytes(const void* data, std::size_t size, std::string& hex_out) {
    hex_out.clear();
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    auto cleanup = [&]() {
        if (hash) BCryptDestroyHash(hash);
        if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    };
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) { cleanup(); return false; }
    DWORD obj_size = 0, hash_len = 0, cb = 0;
    if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_size), sizeof(obj_size), &cb, 0) < 0 ||
        BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hash_len), sizeof(hash_len), &cb, 0) < 0 ||
        hash_len != 32) {
        cleanup();
        return false;
    }
    std::vector<std::uint8_t> obj(obj_size);
    if (BCryptCreateHash(alg, &hash, obj.data(), obj_size, nullptr, 0, 0) < 0) { cleanup(); return false; }
    const auto* ptr = static_cast<const std::uint8_t*>(data);
    std::size_t offset = 0;
    while (offset < size) {
        const ULONG chunk = static_cast<ULONG>(std::min<std::size_t>(size - offset, 1u << 24));
        if (BCryptHashData(hash, const_cast<PUCHAR>(ptr + offset), chunk, 0) < 0) { cleanup(); return false; }
        offset += chunk;
    }
    std::uint8_t digest[32]{};
    if (BCryptFinishHash(hash, digest, static_cast<ULONG>(sizeof(digest)), 0) < 0) { cleanup(); return false; }
    cleanup();
    hex_out = bytes_to_hex(digest, sizeof(digest));
    return true;
}

bool sha256_file(const std::filesystem::path& path, std::string& hex_out) {
    hex_out.clear();
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    auto cleanup = [&]() {
        if (hash) BCryptDestroyHash(hash);
        if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    };
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) { cleanup(); return false; }
    DWORD obj_size = 0, hash_len = 0, cb = 0;
    if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_size), sizeof(obj_size), &cb, 0) < 0 ||
        BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hash_len), sizeof(hash_len), &cb, 0) < 0 ||
        hash_len != 32) {
        cleanup();
        return false;
    }
    std::vector<std::uint8_t> obj(obj_size);
    if (BCryptCreateHash(alg, &hash, obj.data(), obj_size, nullptr, 0, 0) < 0) { cleanup(); return false; }
    std::vector<char> buf(1u << 16);
    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::streamsize got = in.gcount();
        if (got > 0 && BCryptHashData(hash, reinterpret_cast<PUCHAR>(buf.data()), static_cast<ULONG>(got), 0) < 0) {
            cleanup();
            return false;
        }
    }
    if (!in.eof()) { cleanup(); return false; }
    std::uint8_t digest[32]{};
    if (BCryptFinishHash(hash, digest, static_cast<ULONG>(sizeof(digest)), 0) < 0) { cleanup(); return false; }
    cleanup();
    hex_out = bytes_to_hex(digest, sizeof(digest));
    return true;
}

bool file_version_info(const std::filesystem::path& path, std::array<std::uint16_t, 4>& version_out, std::string& text_out) {
    version_out = {};
    text_out.clear();
    DWORD handle = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
    if (size == 0) return false;
    std::vector<std::uint8_t> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return false;
    void* value = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(data.data(), L"\\", &value, &len) || !value || len < sizeof(VS_FIXEDFILEINFO)) return false;
    const auto* fi = static_cast<const VS_FIXEDFILEINFO*>(value);
    version_out[0] = HIWORD(fi->dwFileVersionMS);
    version_out[1] = LOWORD(fi->dwFileVersionMS);
    version_out[2] = HIWORD(fi->dwFileVersionLS);
    version_out[3] = LOWORD(fi->dwFileVersionLS);
    char text[64];
    std::snprintf(text, sizeof(text), "%u.%u.%u.%u", version_out[0], version_out[1], version_out[2], version_out[3]);
    text_out = text;
    return true;
}

LatewarpModuleInfo Latewarp12::inspect_loaded_module() {
    LatewarpModuleInfo info{};
    std::vector<HMODULE> modules(1024);
    DWORD bytes = 0;
    for (;;) {
        if (!K32EnumProcessModules(GetCurrentProcess(), modules.data(), static_cast<DWORD>(modules.size() * sizeof(HMODULE)), &bytes)) {
            return info;
        }
        if (bytes <= modules.size() * sizeof(HMODULE)) break;
        modules.resize(bytes / sizeof(HMODULE) + 64);
    }
    const DWORD count = bytes / sizeof(HMODULE);
    std::vector<wchar_t> file(32768);
    for (DWORD i = 0; i < count; ++i) {
        const DWORD n = GetModuleFileNameW(modules[i], file.data(), static_cast<DWORD>(file.size()));
        if (!n || n >= file.size()) continue;
        const std::filesystem::path p(file.data(), file.data() + n);
        if (_wcsicmp(p.filename().c_str(), L"nvngx_latewarp.dll") != 0) continue;
        ++info.module_count;
        if (!info.loaded) {
            info.loaded = true;
            info.path = p;
            file_version_info(p, info.version, info.version_string);
            sha256_file(p, info.sha256);
        }
    }
    return info;
}

Latewarp12::~Latewarp12() { shutdown(); }

bool Latewarp12::check(int result, const char* what) {
    if (NVSDK_NGX_SUCCEED(static_cast<NVSDK_NGX_Result>(result))) return true;
    std::ostringstream s; s << what << " failed: 0x" << std::hex << static_cast<unsigned>(result);
    status_ = s.str();
    return false;
}

bool Latewarp12::initialize(ID3D12Device* device, const std::filesystem::path& feature_dir, const std::filesystem::path& log_dir) {
    if (initialized_) return supported_;
    device_ = device;
    if (!std::filesystem::is_regular_file(feature_dir / L"nvngx_latewarp.dll")) { status_ = "nvngx_latewarp.dll missing next to the presenter"; return false; }
    const auto folder = std::filesystem::absolute(feature_dir);
    feature_dir_ = folder;
    const auto logs = std::filesystem::absolute(log_dir);
    std::filesystem::create_directories(logs);
    const wchar_t* paths[] = {folder.c_str()};
    NVSDK_NGX_FeatureCommonInfo common{};
    common.PathListInfo.Path = paths; common.PathListInfo.Length = 1;
    if (!check(NVSDK_NGX_D3D12_Init(kAppId, logs.c_str(), device, &common, NVSDK_NGX_Version_API), "NGX init")) return false;
    initialized_ = true;
    Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumAdapterByLuid(device->GetAdapterLuid(), IID_PPV_ARGS(&adapter)))) {
        status_ = "adapter lookup failed"; return false;
    }
    NVSDK_NGX_FeatureDiscoveryInfo info{};
    info.SDKVersion = NVSDK_NGX_Version_API;
    info.Identifier.IdentifierType = NVSDK_NGX_Application_Identifier_Type_Application_Id;
    info.Identifier.v.ApplicationId = kAppId;
    info.FeatureID = NVSDK_NGX_Feature_Reserved15;
    info.ApplicationDataPath = logs.c_str();
    info.FeatureInfo = &common;
    NVSDK_NGX_FeatureRequirement requirement{};
    if (!check(NVSDK_NGX_D3D12_GetFeatureRequirements(adapter.Get(), &info, &requirement), "feature requirements")) return false;
    if (requirement.FeatureSupported != 0) { status_ = "Latewarp unsupported on this GPU/driver"; return false; }
    if (!check(NVSDK_NGX_D3D12_AllocateParameters(&params_), "allocate parameters")) return false;
    module_info_ = inspect_loaded_module();
    supported_ = true;
    status_ = "ready";
    return true;
}

void Latewarp12::release_feature() {
    if (feature_) { NVSDK_NGX_D3D12_ReleaseFeature(feature_); feature_ = nullptr; }
    width_ = height_ = 0;
}

void Latewarp12::shutdown() {
    release_feature();
    if (params_) { NVSDK_NGX_D3D12_DestroyParameters(params_); params_ = nullptr; }
    if (initialized_) { NVSDK_NGX_D3D12_Shutdown1(device_); initialized_ = false; }
    supported_ = false;
    module_info_ = {};
}

bool Latewarp12::evaluate(ID3D12GraphicsCommandList* list, const LatewarpInputs& in, bool rendered, const Mat4& target_view,
                          const Mat4& source_view, const Mat4& projection) {
    if (!supported_ || !in.backbuffer || !in.hudless || !in.ui || !in.depth || !in.motion || !in.output) {
        status_ = "missing inputs"; return false;
    }
    if (in.no_warp_mask && (!in.mask_rect.w || !in.mask_rect.h)) {
        status_ = "invalid mask_rect"; return false;
    }
    const auto out = in.output->GetDesc();
    auto* p = params_;
    if (!feature_ || width_ != out.Width || height_ != out.Height) {
        release_feature();
        p->Set("Latewarp.Output.Width", static_cast<unsigned int>(out.Width));
        p->Set("Latewarp.Output.Height", static_cast<unsigned int>(out.Height));
        if (!check(NVSDK_NGX_D3D12_CreateFeature(list, NVSDK_NGX_Feature_Reserved15, p, &feature_), "create feature")) return false;
        width_ = static_cast<std::uint32_t>(out.Width); height_ = out.Height;
        module_info_ = inspect_loaded_module();
        rendered = true;
    }
    p->Set("Latewarp.Backbuffer", in.backbuffer);
    p->Set("Latewarp.HudlessColor", in.hudless);
    p->Set("Latewarp.UIColorAlpha", in.ui);
    p->Set("Depth", in.depth);
    p->Set("MotionVectors", in.motion);
    p->Set("Output", in.output);
    p->Set("Latewarp.NoWarpMask", in.no_warp_mask);
    auto subrect = [&](const char* key, const Rect2& r) {
        const std::string k = key;
        p->Set((k + ".Subrect.Base.X").c_str(), r.x); p->Set((k + ".Subrect.Base.Y").c_str(), r.y);
        p->Set((k + ".Subrect.Width").c_str(), r.w); p->Set((k + ".Subrect.Height").c_str(), r.h);
    };
    subrect("Latewarp.Backbuffer", in.color_rect);
    subrect("Latewarp.HudlessColor", in.color_rect);
    subrect("Latewarp.UIColorAlpha", in.color_rect);
    subrect("Latewarp.Output", in.color_rect);
    subrect("Latewarp.Depth", in.depth_rect);
    subrect("Latewarp.MV", in.depth_rect);
    subrect("Latewarp.NoWarpMask", in.no_warp_mask ? in.mask_rect : Rect2{});
    target_ = target_view; source_ = source_view; projection_ = projection;
    p->Set("Latewarp.WorldToViewMatrix", static_cast<void*>(target_.data()));
    p->Set("Latewarp.ViewToClipMatrix", static_cast<void*>(projection_.data()));
    p->Set("Latewarp.PrevRenderedWorldToViewMatrix", static_cast<void*>(source_.data()));
    p->Set("Latewarp.PrevRenderedViewToClipMatrix", static_cast<void*>(projection_.data()));
    p->Set("Latewarp.DepthInverted", in.depth_inverted ? 1u : 0u);
    p->Set("Latewarp.EvalFlags", 0u);
    p->Set("Latewarp.UsePremultiplyUIAlpha", in.ui_premultiplied ? 1u : 0u);
    // Latewarp ignores the target camera on an IsRenderedFrame=1 evaluation and outputs the frame
    // unwarped (verified in tests/pipeline/pipeline_tests.cpp). Register a new frame with a throwaway
    // evaluation, then warp with a normal one, so every presented image uses the requested camera.
    if (rendered) {
        p->Set("Latewarp.IsRenderedFrame", 1u);
        p->Set("Latewarp.FrameID", ++frame_id_);
        if (!check(NVSDK_NGX_D3D12_EvaluateFeature(list, feature_, p, nullptr), "evaluate (register frame)")) return false;
        D3D12_RESOURCE_BARRIER uav{};
        uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        uav.UAV.pResource = in.output;
        list->ResourceBarrier(1, &uav);
    }
    p->Set("Latewarp.IsRenderedFrame", 0u);
    p->Set("Latewarp.FrameID", ++frame_id_);
    if (!check(NVSDK_NGX_D3D12_EvaluateFeature(list, feature_, p, nullptr), "evaluate")) return false;
    status_ = "ok";
    return true;
}

}  // namespace fw
