// The X-Ray adapter's mouse feed: see xray_input.hpp.
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include "addon/game_cost.hpp"
#include <initguid.h>
#include <dinput.h>

#include "addon/adapters/xray_input.hpp"
#include "addon/adapters/toolkit/mouse_capture.hpp"
#include "addon/diag.hpp"
#include "addon/input_feed.hpp"

#include <atomic>
#include <mutex>
#include <wrl/client.h>

namespace fw::adapters::xray_input {
namespace {

using GetDeviceDataFn = HRESULT(STDMETHODCALLTYPE*)(void* self, DWORD cb, DIDEVICEOBJECTDATA* od, DWORD* inout, DWORD flags);
using GetCapabilitiesFn = HRESULT(STDMETHODCALLTYPE*)(void* self, DIDEVCAPS* caps);
using GetPropertyFn = HRESULT(STDMETHODCALLTYPE*)(void* self, REFGUID prop, DIPROPHEADER* header);
// IDirectInputDevice8 slots: IUnknown 0-2, GetCapabilities 3, EnumObjects 4, GetProperty 5, ... GetDeviceData 10.
constexpr int kSlotCaps = 3, kSlotProperty = 5, kSlotData = 10;

struct Table { void** table = nullptr; GetDeviceDataFn data = nullptr; };
Table g_tables[2];  // (the A and W devices' tables; the same one twice is kept once)
std::atomic<int> g_table_count{0};
std::once_flag g_once;
const char* g_result = "not installed";

LONG64 qpc() { LARGE_INTEGER q; QueryPerformanceCounter(&q); return q.QuadPart; }

// What the game has read of its mouse since take_reads, and the device it read it from (for the peek at what it has not).
std::mutex g_reads_mutex;
Reads g_reads;
Microsoft::WRL::ComPtr<IUnknown> g_read_device;

void sum_read(DWORD cb, const DIDEVICEOBJECTDATA* od, DWORD count, long& dx, long& dy) {
    dx = dy = 0;
    for (DWORD i = 0; i < count; ++i) {
        const auto* r = reinterpret_cast<const DIDEVICEOBJECTDATA*>(reinterpret_cast<const std::uint8_t*>(od) + std::size_t(i) * cb);
        if (r->dwOfs == DIMOFS_X) dx += LONG(r->dwData);
        else if (r->dwOfs == DIMOFS_Y) dy += LONG(r->dwData);
    }
}

void note_read(void* self, DWORD cb, long dx, long dy, bool overflow) {
    g_reads.invalid |= overflow || cb != sizeof(DIDEVICEOBJECTDATA) || (g_read_device && g_read_device.Get() != self);
    g_reads.dx += dx; g_reads.dy += dy;
    g_reads.qpc = qpc();
    g_read_device = static_cast<IUnknown*>(self);
}

const Table* table_of(void* self) {
    void** t = *reinterpret_cast<void***>(self);
    const int n = g_table_count.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i) if (g_tables[i].table == t) return &g_tables[i];
    return nullptr;
}

// A mouse whose axes report movement (relative - the default): the only reads noted. Asked at each read, not remembered by pointer -
// a device released and another made at the same address (a keyboard, a mouse set to absolute axes) is never taken for the old one.
bool is_mouse(void* self) {
    void** vt = *reinterpret_cast<void***>(self);
    DIDEVCAPS caps{};
    caps.dwSize = sizeof(caps);
    if (FAILED(reinterpret_cast<GetCapabilitiesFn>(vt[kSlotCaps])(self, &caps)) || GET_DIDEVICE_TYPE(caps.dwDevType) != DI8DEVTYPE_MOUSE)
        return false;
    DIPROPDWORD mode{};
    mode.diph.dwSize = sizeof(mode);
    mode.diph.dwHeaderSize = sizeof(DIPROPHEADER);
    mode.diph.dwHow = DIPH_DEVICE;
    return SUCCEEDED(reinterpret_cast<GetPropertyFn>(vt[kSlotProperty])(self, DIPROP_AXISMODE, &mode.diph)) && mode.dwData == DIPROPAXISMODE_REL;
}

// The game's buffered read, passed on unchanged: only noted (what it read, when, from which device) while a view turn can use it.
HRESULT STDMETHODCALLTYPE get_device_data(void* self, DWORD cb, DIDEVICEOBJECTDATA* od, DWORD* inout, DWORD flags) {
    game_cost::Scope cost(game_cost::kCameraInput);  // (E028: ours; the game's read itself under game_original)
    const Table* t = table_of(self);
    if (!t || !t->data) return DIERR_GENERIC;
    if (!od || !inout || (flags & DIGDD_PEEK) || cb < sizeof(DIDEVICEOBJECTDATA) || !is_mouse(self)) {
        game_cost::Scope game(game_cost::kGameOriginal);
        return t->data(self, cb, od, inout, flags);
    }
    // Serialize a consuming read with its accounting and the render-thread peek.
    std::lock_guard lock(g_reads_mutex);
    HRESULT hr;
    {
        game_cost::Scope game(game_cost::kGameOriginal);
        hr = t->data(self, cb, od, inout, flags);
    }
    if (hr != DI_OK && hr != DI_BUFFEROVERFLOW) {
        g_reads.invalid = true;
        xray_capture::note_engine_read(qpc(), hr, 0, 0);  // (E030: the engine's mouse not acquired, or lost)
        return hr;
    }
    long dx = 0, dy = 0;
    sum_read(cb, od, *inout, dx, dy);
    xray_capture::note_engine_read(qpc(), hr, dx, dy);  // (E030: the engine received its mouse - toolkit/mouse_capture.hpp)
    if (input_feed::observe_reads()) note_read(self, cb, dx, dy, hr == DI_BUFFEROVERFLOW);
    else { g_read_device.Reset(); g_reads = {}; }
    return hr;
}

bool patch(void** table, int slot, void* hook) {
    DWORD protect = 0;
    if (!VirtualProtect(&table[slot], sizeof(void*), PAGE_EXECUTE_READWRITE, &protect)) return false;
    InterlockedExchangePointer(&table[slot], hook);
    VirtualProtect(&table[slot], sizeof(void*), protect, &protect);
    FlushInstructionCache(GetCurrentProcess(), &table[slot], sizeof(void*));
    return true;
}

void take_table(void** table) {
    const int n = g_table_count.load();
    for (int i = 0; i < n; ++i) if (g_tables[i].table == table) return;
    if (n >= 2 || table[kSlotData] == reinterpret_cast<void*>(&get_device_data)) return;
    g_tables[n].table = table;
    g_tables[n].data = reinterpret_cast<GetDeviceDataFn>(table[kSlotData]);
    g_table_count.store(n + 1, std::memory_order_release);  // (known before the hooks can be reached)
    if (patch(table, kSlotData, reinterpret_cast<void*>(&get_device_data))) {
        g_result = nullptr;
        xray_capture::g_engine.hooked.store(true, std::memory_order_relaxed);
    }
}

void do_install() {
    HMODULE dinput = LoadLibraryW(L"dinput8.dll");
    if (!dinput) { g_result = "dinput8.dll not loaded"; return; }
    using CreateFn = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    const auto create = reinterpret_cast<CreateFn>(GetProcAddress(dinput, "DirectInput8Create"));
    if (!create) { g_result = "no DirectInput8Create"; return; }
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    {
        IDirectInput8W* di = nullptr;
        if (SUCCEEDED(create(instance, DIRECTINPUT_VERSION, IID_IDirectInput8W, reinterpret_cast<void**>(&di), nullptr)) && di) {
            IDirectInputDevice8W* dev = nullptr;
            if (SUCCEEDED(di->CreateDevice(GUID_SysMouse, &dev, nullptr)) && dev) { take_table(*reinterpret_cast<void***>(dev)); dev->Release(); }
            di->Release();
        }
    }
    {
        IDirectInput8A* di = nullptr;
        if (SUCCEEDED(create(instance, DIRECTINPUT_VERSION, IID_IDirectInput8A, reinterpret_cast<void**>(&di), nullptr)) && di) {
            IDirectInputDevice8A* dev = nullptr;
            if (SUCCEEDED(di->CreateDevice(GUID_SysMouse, &dev, nullptr)) && dev) { take_table(*reinterpret_cast<void***>(dev)); dev->Release(); }
            di->Release();
        }
    }
    if (g_result) g_result = g_table_count.load() == 0 ? "no DirectInput mouse device could be made" : "buffered mouse hook failed";
}

// E030: what the foreground mouse observer's judge of the engine's mouse (toolkit/mouse_capture.hpp, judged in toolkit/mouse_observer.cpp, which
// is built without ReShade for its own tests) takes from here: the switch, this hook on the engine's reads, and the log.
bool capture_enabled() {
    char value[8] = {};
    size_t size = sizeof(value);
    return !(reshade::get_config_value(nullptr, "FrameWarp", "XRayInputCapture", value, &size) && value[0] == '0');
}
void capture_log(bool warning, const char* text) { diag_log(warning ? reshade::log::level::warning : reshade::log::level::info, text); }
const xray_capture::Binding g_capture_binding{&capture_enabled, &install, &capture_log};
// (bound as the add-on loads: the observer is started only later, at a present)
[[maybe_unused]] const bool g_capture_bound = (xray_capture::g_binding.store(&g_capture_binding, std::memory_order_release), true);

}  // namespace

const char* install() {
    std::call_once(g_once, do_install);
    return g_result;
}

Reads take_reads(bool peek) {
    std::lock_guard lock(g_reads_mutex);
    Reads r = g_reads;
    g_reads = {};
    auto device = std::move(g_read_device);
    if (!peek || !device || r.invalid) return r;
    const Table* t = table_of(device.Get());
    if (!t || !t->data) return r;
    DIDEVICEOBJECTDATA od[512];
    DWORD count = 512;
    if (t->data(device.Get(), sizeof(*od), od, &count, DIGDD_PEEK) != DI_OK || count >= 512) return r;
    for (DWORD i = 0; i < count; ++i) {
        if (od[i].dwOfs == DIMOFS_X) r.unread_x += LONG(od[i].dwData);
        else if (od[i].dwOfs == DIMOFS_Y) r.unread_y += LONG(od[i].dwData);
    }
    r.peeked = true;
    return r;
}

}  // namespace fw::adapters::xray_input
