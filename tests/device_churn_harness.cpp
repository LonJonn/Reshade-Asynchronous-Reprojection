// A game's start, without the game: threads compile many Direct3D 12 pipelines on the main device while the main thread creates and
// releases extra devices, as S.T.A.L.K.E.R. 2 does about 3 s after its first frame (E050: driver threads faulted in D3DSCache.dll then).
// Not a CTest. Alone it tests Windows and the driver; with ReShade's dxgi.dll beside it, ReShade; with FrameWarp.addon64 too, the add-on.
//   device_churn_harness.exe [seconds] [threads] [adapters] [hold]
// adapters: the ones the extra devices are made on, by number ("1", "12"), or "none" (the main device: the first NVIDIA one). hold: one
// reference to each extra device is kept, so that none is ever destroyed.
// Exit code: 0 no fault, 3 a fault (its module and offset printed), 4 nothing moved for 8 s, 2 set-up failed.
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
using Microsoft::WRL::ComPtr;

namespace {
std::atomic<bool> g_stop{false};
std::atomic<unsigned> g_made{0}, g_failed{0}, g_devices{0};
std::atomic<DWORD> g_main_thread{0};

void where(void* address, char* out, std::size_t size) {
    HMODULE m = nullptr;
    char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<char*>(address), &m)) GetModuleFileNameA(m, name, MAX_PATH);
    const char* base = std::strrchr(name, '\\');
    std::snprintf(out, size, "%s+0x%llx", base ? base + 1 : name, static_cast<unsigned long long>(static_cast<char*>(address) - reinterpret_cast<char*>(m)));
}
// (last in line, so that ReShade's and the add-on's own handlers have seen it first)
LONG CALLBACK on_fault(EXCEPTION_POINTERS* e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION && e->ExceptionRecord->ExceptionCode != 0xC0000374) return EXCEPTION_CONTINUE_SEARCH;
    void* frames[24];
    const USHORT n = CaptureStackBackTrace(0, 24, frames, nullptr);
    char at[MAX_PATH + 32];
    where(e->ExceptionRecord->ExceptionAddress, at, sizeof(at));
    static std::atomic<bool> told{false};
    if (told.exchange(true)) Sleep(INFINITE);  // (one report: the first)
    std::printf("FAULT %08lx at %s on %s, after %u pipelines and %u extra devices\n", e->ExceptionRecord->ExceptionCode, at,
                GetCurrentThreadId() == g_main_thread ? "the main thread" : "a compiling thread", g_made.load(), g_devices.load());
    for (USHORT i = 0; i < n; ++i) { where(frames[i], at, sizeof(at)); std::printf("  %s\n", at); }
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_CONTINUE_SEARCH;
}

ComPtr<ID3D12RootSignature> root_for(ID3D12Device* device) {
    D3D12_ROOT_PARAMETER p{};
    p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    const D3D12_ROOT_SIGNATURE_DESC d{1, &p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob;
    ComPtr<ID3D12RootSignature> root;
    if (SUCCEEDED(D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr))) device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root));
    return root;
}
// Half of the shaders are new in every run (misses, stored in the cache), half the same in every run (found there).
void compile(ID3D12Device* device, ID3D12RootSignature* root, unsigned thread, unsigned seed) {
    for (unsigned i = 0; !g_stop; ++i) {
        const unsigned number = i & 1 ? thread * 100000 + i % 400 : seed + thread * 1000003u + i;
        char text[600];
        std::snprintf(text, sizeof(text), "RWByteAddressBuffer u:register(u0);[numthreads(8,8,1)]void main(uint3 i:SV_DispatchThreadID){uint v=u.Load(i.x*4)+%uu;"
                      "[loop]for(uint k=0;k<%uu;++k){v=v*%uu+(v>>%u);if(v&%uu)v^=u.Load((v&255)*4);}u.Store(i.y*4,v);}", number, 5 + number % 40, number | 1, 1 + number % 15, 1u << (number % 31));
        ComPtr<ID3DBlob> code;
        if (FAILED(D3DCompile(text, std::strlen(text), nullptr, nullptr, nullptr, "main", "cs_5_1", 0, 0, &code, nullptr))) { ++g_failed; continue; }
        D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
        d.pRootSignature = root;
        d.CS = {code->GetBufferPointer(), code->GetBufferSize()};
        ComPtr<ID3D12PipelineState> pso;
        if (FAILED(device->CreateComputePipelineState(&d, IID_PPV_ARGS(&pso)))) ++g_failed; else ++g_made;
    }
}
}  // namespace

int main(int argc, char** argv) {
    const int seconds = argc > 1 ? std::atoi(argv[1]) : 20, threads = argc > 2 ? std::atoi(argv[2]) : 4;
    const std::string extra = argc > 3 ? argv[3] : "1";
    const bool hold = argc > 4 && std::string(argv[4]) == "hold";
    g_main_thread = GetCurrentThreadId();
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    AddVectoredExceptionHandler(0, on_fault);
    ComPtr<IDXGIFactory4> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return 2;
    ComPtr<IDXGIAdapter1> main_adapter;
    std::vector<ComPtr<IDXGIAdapter1>> adapters;
    ComPtr<IDXGIAdapter1> a;
    for (UINT i = 0; factory->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d;
        a->GetDesc1(&d);
        std::printf("adapter %u: %ls (vendor %04x, flags %u, LUID %08lx)\n", i, d.Description, d.VendorId, d.Flags, d.AdapterLuid.LowPart);
        ComPtr<IDXGIOutput> o;
        for (UINT k = 0; a->EnumOutputs(k, &o) != DXGI_ERROR_NOT_FOUND; ++k) { DXGI_OUTPUT_DESC od; o->GetDesc(&od); std::printf("  shows %ls\n", od.DeviceName); o.Reset(); }
        if (d.VendorId == 0x10DE && !main_adapter) main_adapter = a;
        adapters.push_back(a);
        a.Reset();
    }
    ComPtr<ID3D12Device> device;
    if (!main_adapter || FAILED(D3D12CreateDevice(main_adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)))) { std::printf("no NVIDIA device\n"); return 2; }
    const ComPtr<ID3D12RootSignature> root = root_for(device.Get());
    if (!root) return 2;
    std::vector<ComPtr<IDXGIAdapter1>> churn;
    for (const char c : extra)
        if (c >= '0' && c <= '9' && std::size_t(c - '0') < adapters.size()) churn.push_back(adapters[std::size_t(c - '0')]);
    std::vector<ComPtr<ID3D12Device>> held(churn.size());
    const unsigned seed = GetTickCount();
    std::vector<std::thread> pool;
    for (int t = 0; t < threads; ++t) pool.emplace_back(compile, device.Get(), root.Get(), unsigned(t), seed);
    const ULONGLONG end = GetTickCount64() + ULONGLONG(seconds) * 1000;
    unsigned last = 0;
    std::thread([] {
        for (unsigned before = ~0u, still = 0;; Sleep(1000)) {
            const unsigned now = g_made + g_devices;
            still = now == before ? still + 1 : 0;
            before = now;
            if (still >= 8 && !g_stop) { std::printf("HANG: nothing moved for 8 s, after %u pipelines and %u extra devices\n", g_made.load(), g_devices.load()); TerminateProcess(GetCurrentProcess(), 4); }
        }
    }).detach();
    while (GetTickCount64() < end) {
        for (std::size_t i = 0; i < churn.size(); ++i) {
            ComPtr<ID3D12Device> d;
            if (FAILED(D3D12CreateDevice(churn[i].Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&d)))) continue;
            ++g_devices;
            if (hold && !held[i]) held[i] = d;
            last = unsigned(d.Reset());  // (0: it was the last reference, the device is destroyed)
        }
        Sleep(churn.empty() ? 50 : 1);
    }
    g_stop = true;
    for (auto& t : pool) t.join();
    for (auto& d : held) d.Detach();  // (never given back, at the end neither: the main device's driver threads may still compile)
    std::printf("no fault: %u pipelines (%u refused), %u extra devices made and released (last count %u), removed reason %08lx\n",
                g_made.load(), g_failed.load(), g_devices.load(), last, static_cast<unsigned long>(device->GetDeviceRemovedReason()));
    return g_failed ? 2 : 0;
}
