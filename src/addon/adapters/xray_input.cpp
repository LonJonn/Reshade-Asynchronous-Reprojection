// The X-Ray adapter's mouse feed: see xray_input.hpp.
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <initguid.h>
#include <dinput.h>

#include "addon/adapters/xray_input.hpp"
#include "addon/input_feed.hpp"

#include <atomic>
#include <cstring>
#include <mutex>
#include <wrl/client.h>

namespace fw::adapters::xray_input {
namespace {

using GetDeviceStateFn = HRESULT(STDMETHODCALLTYPE*)(void* self, DWORD cb, void* data);
using GetDeviceDataFn = HRESULT(STDMETHODCALLTYPE*)(void* self, DWORD cb, DIDEVICEOBJECTDATA* od, DWORD* inout, DWORD flags);
using GetCapabilitiesFn = HRESULT(STDMETHODCALLTYPE*)(void* self, DIDEVCAPS* caps);
using GetPropertyFn = HRESULT(STDMETHODCALLTYPE*)(void* self, REFGUID prop, DIPROPHEADER* header);
// IDirectInputDevice8 slots: IUnknown 0-2, GetCapabilities 3, EnumObjects 4, GetProperty 5, ... GetDeviceState 9, GetDeviceData 10.
constexpr int kSlotCaps = 3, kSlotProperty = 5, kSlotState = 9, kSlotData = 10;

struct Table { void** table = nullptr; GetDeviceStateFn state = nullptr; GetDeviceDataFn data = nullptr; };
Table g_tables[2];  // (the A and W devices' tables; the same one twice is kept once)
std::atomic<int> g_table_count{0};
std::once_flag g_once;
const char* g_result = "not installed";

// (a read that gave no records and was fed only by a record appended: the time, qpc - see get_device_data)
std::atomic<LONG64> g_appended_qpc{0};
LONG64 qpc() { LARGE_INTEGER q; QueryPerformanceCounter(&q); return q.QuadPart; }
LONG64 qpc_freq() { static const LONG64 f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return q.QuadPart; }(); return f; }

// What the game has read of its mouse since take_reads, and the device it read it from (for the peek at what it has not).
std::mutex g_reads_mutex;
Reads g_reads;
Microsoft::WRL::ComPtr<IUnknown> g_read_device;

void note_read(void* self, DWORD cb, const DIDEVICEOBJECTDATA* od, DWORD count, bool overflow) {
    long dx = 0, dy = 0;
    for (DWORD i = 0; i < count; ++i) {
        const auto* r = reinterpret_cast<const DIDEVICEOBJECTDATA*>(reinterpret_cast<const std::uint8_t*>(od) + std::size_t(i) * cb);
        if (r->dwOfs == DIMOFS_X) dx += LONG(r->dwData);
        else if (r->dwOfs == DIMOFS_Y) dy += LONG(r->dwData);
    }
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

// A mouse whose axes report movement (relative - the default): the only reads fed. Asked at each read, not remembered by pointer -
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

HRESULT STDMETHODCALLTYPE get_device_state(void* self, DWORD cb, void* data) {
    const Table* t = table_of(self);
    if (!t || !t->state) return DIERR_GENERIC;
    const HRESULT hr = t->state(self, cb, data);
    if (hr != DI_OK || !data || (cb != sizeof(DIMOUSESTATE) && cb != sizeof(DIMOUSESTATE2)) || !is_mouse(self)) return hr;
    int dx = 0, dy = 0;
    input_feed::change_at_read(dx, dy);
    if (!dx && !dy) return hr;
    auto* m = static_cast<DIMOUSESTATE*>(data);
    m->lX += dx; m->lY += dy;
    input_feed::placed(dx, dy, dx, dy);
    return hr;
}

HRESULT STDMETHODCALLTYPE get_device_data(void* self, DWORD cb, DIDEVICEOBJECTDATA* od, DWORD* inout, DWORD flags) {
    const Table* t = table_of(self);
    if (!t || !t->data) return DIERR_GENERIC;
    const DWORD capacity = inout ? *inout : 0;
    // Serialize a consuming read with its accounting and the render-thread peek.
    if (!od || !inout || (flags & DIGDD_PEEK) || cb < sizeof(DIDEVICEOBJECTDATA) || !is_mouse(self))
        return t->data(self, cb, od, inout, flags);
    std::unique_lock lock(g_reads_mutex);
    const HRESULT hr = t->data(self, cb, od, inout, flags);
    if (hr != DI_OK && hr != DI_BUFFEROVERFLOW) { g_reads.invalid = true; return hr; }
    if (input_feed::observe_reads()) note_read(self, cb, od, *inout, hr == DI_BUFFEROVERFLOW);
    else { g_read_device.Reset(); g_reads = {}; }
    lock.unlock();
    if (capacity == INFINITE) return hr;
    // (a read the device gave nothing to, fed by a record appended: a game that reads until it is handed no records would read again
    // at once - a change found then waits 2 ms, so such a loop ends)
    const bool empty = *inout == 0;
    if (empty && qpc() - g_appended_qpc.load(std::memory_order_relaxed) < qpc_freq() / 500) return hr;
    int d[2] = {0, 0};
    input_feed::change_at_read(d[0], d[1]);
    if (!d[0] && !d[1]) return hr;
    // Into the records the game reads: added to an X / Y record already there, else one appended (room permitting).
    auto at = [&](DWORD i) { return reinterpret_cast<DIDEVICEOBJECTDATA*>(reinterpret_cast<std::uint8_t*>(od) + std::size_t(i) * cb); };
    bool placed[2] = {d[0] == 0, d[1] == 0};
    const DWORD ofs[2] = {DIMOFS_X, DIMOFS_Y};
    for (int k = 0; k < 2; ++k) {
        if (placed[k]) continue;
        for (DWORD i = 0; i < *inout && !placed[k]; ++i)
            if (at(i)->dwOfs == ofs[k]) { at(i)->dwData = DWORD(LONG(at(i)->dwData) + d[k]); placed[k] = true; }
        if (!placed[k] && *inout < capacity) {
            DIDEVICEOBJECTDATA* r = at(*inout);
            std::memset(r, 0, cb);
            r->dwOfs = ofs[k];
            r->dwData = DWORD(LONG(d[k]));
            r->dwTimeStamp = *inout ? at(*inout - 1)->dwTimeStamp : GetTickCount();
            r->dwSequence = *inout ? at(*inout - 1)->dwSequence : 0;
            ++*inout;
            placed[k] = true;
        }
    }
    if (!placed[0] || !placed[1]) input_feed::missed();
    input_feed::placed(d[0], d[1], placed[0] ? d[0] : 0, placed[1] ? d[1] : 0);
    if (empty && *inout) g_appended_qpc.store(qpc(), std::memory_order_relaxed);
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
    g_tables[n].state = reinterpret_cast<GetDeviceStateFn>(table[kSlotState]);
    g_tables[n].data = reinterpret_cast<GetDeviceDataFn>(table[kSlotData]);
    g_table_count.store(n + 1, std::memory_order_release);  // (known before the hooks can be reached)
    if (patch(table, kSlotData, reinterpret_cast<void*>(&get_device_data))) {
        patch(table, kSlotState, reinterpret_cast<void*>(&get_device_state));
        g_result = nullptr;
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
