// The Streamline side of tests/harness/exit_harness.cpp (built as sl.interposer.dll beside it): the three calls the add-on hooks, doing nothing,
// and one more reference to the game's device held until this module goes - during the process's exit, as nvngx_dlss.dll does (E050).
#include <windows.h>
#include <unknwn.h>
#include <cstdint>

namespace {
volatile std::uint64_t g_calls = 0;
struct Kept {
    IUnknown* device = nullptr;
    ~Kept() { if (device) device->Release(); }
} g_kept;
__declspec(noinline) int counted(std::uint64_t a, std::uint64_t b) {
    g_calls = g_calls * 31 + a;
    g_calls = g_calls * 17 + b;
    return 0;
}
}  // namespace
#define API extern "C" __declspec(dllexport) __declspec(noinline)
API int slSetConstants(const void* c, const void* f, const void* v) { return counted(std::uint64_t(c), std::uint64_t(f)) + counted(std::uint64_t(v), 1); }
API int slSetTagForFrame(const void* f, const void* v, const void* t, std::uint32_t n, void* l) { return counted(std::uint64_t(f), std::uint64_t(v)) + counted(std::uint64_t(t), n) + counted(std::uint64_t(l), 2); }
API int slSetD3DDevice(void* device) {
    g_kept.device = static_cast<IUnknown*>(device);
    g_kept.device->AddRef();
    return counted(std::uint64_t(device), 3);
}
