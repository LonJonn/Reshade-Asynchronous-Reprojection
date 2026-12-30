// The mouse handed to the game early (E140, a trial): see mouse_lead.hpp.
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <initguid.h>
#include <dinput.h>
#include <intrin.h>
#include <psapi.h>
#include "addon/camera/mouse_lead.hpp"
#include "addon/adapters/toolkit/mouse_observer.hpp"
#include "addon/diagnostics/diag.hpp"
#include "addon/diagnostics/game_cost.hpp"
#include "addon/support/inline_hook.hpp"

#include <atomic>
#include <cstdio>
#include <mutex>

namespace fw::mouse_lead {
namespace {

using QWORD = unsigned __int64;  // (NEXTRAWINPUTBLOCK wants it, windows.h has none)

using namespace mouselead;
namespace observer = adapters::mouse_observer;

LONG64 qpc() { LARGE_INTEGER q; QueryPerformanceCounter(&q); return q.QuadPart; }
LONG64 qpc_freq() { static const LONG64 f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return q.QuadPart; }(); return f; }
double since(LONG64 from, LONG64 now) { return from ? double(now - from) / double(qpc_freq()) : 1e9; }

std::atomic<Channel*> g_channel{nullptr};
std::atomic<bool> g_live{false};   // switched on, or something is still lent: the hooks do something
std::atomic<bool> g_bench{false};

// Everything below under g_mutex (the reads come on the game's threads, the maintenance on ours).
std::mutex g_mutex;
const Shared* g_shared = nullptr;
Present g_present;
Books g_books;
Buttons g_buttons;
LONG g_latched = kOn;         // a reason that stays for the session (an anti-cheat, a hook that failed)
LONG g_kind = kKindNone;      // the way of reading that is lent to
LONG64 g_moved[4] = {};       // when a read of each kind last brought movement
LONG64 g_two_ways = 0, g_absolute = 0, g_read = 0, g_not_taken = 0;
int g_untaken = 0;
bool g_was_button = false;
LONG64 g_changed = 0;         // the last read that was changed

struct Range { std::uintptr_t begin = 0, end = 0; bool holds(const void* p) const { const auto a = reinterpret_cast<std::uintptr_t>(p); return a >= begin && a < end; } };
Range range_of(HMODULE m) {
    if (!m) return {};
    const auto base = reinterpret_cast<std::uintptr_t>(m);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(m)->e_lfanew);
    return {base, base + nt->OptionalHeader.SizeOfImage};
}
Range g_reshade, g_dinput;    // (who reads for itself, not for the game's camera: ReShade; DirectInput, which is lent to at its own reads)

bool in_front() {
    if (g_bench.load(std::memory_order_relaxed)) return true;
    DWORD pid = 0;
    const HWND w = GetForegroundWindow();
    return w && GetWindowThreadProcessId(w, &pid) && pid == GetCurrentProcessId();
}
int buttons_now() {
    if (g_bench.load(std::memory_order_relaxed)) return -1;
    int held = 0;
    for (const int key : {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2}) if (GetAsyncKeyState(key) & 0x8000) held |= 1;
    return held;
}

// (under g_mutex) What a read should hold beside the hand now, and why nothing.
LONG target_now(LONG64 now, unsigned down, unsigned up, long out[2]) {
    Channel* const c = g_channel.load(std::memory_order_relaxed);
    out[0] = out[1] = 0;
    const bool button = g_buttons.add(now, qpc_freq(), down, up, buttons_now());
    if (!g_shared) return kOff;
    Moment m{now, qpc_freq(), g_latched, in_front(), button};
    if (m.refused == kOn) {
        if (g_present.adapter_turns) m.refused = kAdapterTurns;
        else if (since(g_two_ways, now) < 5) m.refused = kTwoWays;
        else if (since(g_absolute, now) < 5) m.refused = kAbsolute;
        else if (since(g_not_taken, now) < 30) m.refused = kNotTaken;
    }
    const LONG why = wanted(*c, g_shared->feed, g_shared->settings, g_shared->overlay_open != 0, m, out);
    if (why == kButton && !g_was_button && !g_books.settled()) InterlockedIncrement64(&c->at_buttons);
    g_was_button = why == kButton;
    return why;
}

// (under g_mutex) One read of the game's: the hand's movement in it, its buttons. out: what is put in beside it. Then handed() says what was.
void plan_read(Kind kind, LONG64 now, long x, long y, unsigned down, unsigned up, long out[2]) {
    out[0] = out[1] = 0;
    if (x || y) {
        g_moved[kind] = now;
        for (int k = kKindMessages; k <= kKindDirectInput; ++k) if (k != kind && since(g_moved[k], now) < 1) g_two_ways = now;
    }
    long target[2];
    target_now(now, down, up, target);
    if (g_books.settled()) { if (target[0] || target[1]) g_kind = kind; }
    else if (kind != g_kind) return;  // (what was lent one way is taken back that way)
    if (kind == g_kind) g_read = now;
    // (the ReShade menu keeps raw input from the game: nothing is counted that may not arrive)
    if (kind != kKindDirectInput && g_shared && g_shared->overlay_open) return;
    g_books.plan(target, out);
}
void handed(LONG64 now, long x, long y, const long put[2]) {
    Channel* const c = g_channel.load(std::memory_order_relaxed);
    g_books.handed(*c, now, x, y, put[0], put[1]);
    if (put[0] || put[1]) g_changed = now;
}
// Switched off, and the last read that was changed is well past: a game may read one message twice, and has to be told the same twice.
bool done(LONG64 now) { return g_books.settled() && since(g_changed, now) > 0.1; }

// --- raw input, message by message ---
using RawDataFn = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using RawBufferFn = UINT(WINAPI*)(PRAWINPUT, PUINT, UINT);
InlineHook g_data_hook, g_buffer_hook;
RawDataFn g_raw_data = nullptr;
RawBufferFn g_raw_buffer = nullptr;

// The message the game's input thread took last (the observer's hook says so, before the game reads it): each message is given once, however
// often it is read.
struct Message { HRAWINPUT handle = nullptr; DWORD thread = 0; bool decided = false; long put[2] = {}; };
Message g_message;
HWND g_window = nullptr;      // where the game's WM_INPUT goes
HANDLE g_device = nullptr;    // the mouse that spoke last
LONG64 g_posted = 0;          // when our own message was posted and not seen yet (0: none)
std::uint32_t g_serial = 0;

constexpr std::uint64_t kOwnMark = 0x4C41525200000000ull;  // 'LARR': never a handle of Windows', which fit in 32 bits
bool own_handle(HRAWINPUT h) { return (reinterpret_cast<std::uint64_t>(h) & 0xFFFFFFFF00000000ull) == kOwnMark; }

// The observer's hook, on the game's input thread, for each WM_INPUT taken from the queue. true: our own, which is no movement of the hand's.
bool on_message(const MSG& m) {
    const auto h = reinterpret_cast<HRAWINPUT>(m.lParam);
    const bool own = own_handle(h);
    if (!own && !g_live.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(g_mutex);
    g_message = {h, GetCurrentThreadId()};
    if (own) g_posted = 0;
    else if (m.hwnd) g_window = m.hwnd;
    return own;
}

// (under g_mutex) What this message is given: decided the first time it is read, the same each time after.
bool give(HRAWINPUT h, LONG64 now, const RAWMOUSE& mouse, long put[2]) {
    put[0] = put[1] = 0;
    if (g_message.handle != h || g_message.thread != GetCurrentThreadId()) return false;
    if (!g_message.decided) {
        const unsigned flags = mouse.usButtonFlags, down = flags & 0x155, up = (flags & 0x2AA) >> 1;
        plan_read(kKindMessages, now, mouse.lLastX, mouse.lLastY, down, up, g_message.put);
        handed(now, mouse.lLastX, mouse.lLastY, g_message.put);
        g_message.decided = true;
    }
    put[0] = g_message.put[0]; put[1] = g_message.put[1];
    return true;
}

UINT answer_own(HRAWINPUT h, UINT command, LPVOID data, PUINT size) {
    const UINT need = command == RID_HEADER ? sizeof(RAWINPUTHEADER) : sizeof(RAWINPUT);
    if (!size || (command != RID_HEADER && command != RID_INPUT)) { SetLastError(ERROR_INVALID_PARAMETER); return UINT(-1); }
    if (!data) { *size = need; return 0; }
    if (*size < need) { *size = need; SetLastError(ERROR_INSUFFICIENT_BUFFER); return UINT(-1); }
    RAWINPUT r{};
    r.header.dwType = RIM_TYPEMOUSE;
    r.header.dwSize = sizeof(RAWINPUT);
    std::lock_guard lock(g_mutex);
    r.header.hDevice = g_device;
    if (command == RID_INPUT) {
        long put[2];
        give(h, qpc(), r.data.mouse, put);
        r.data.mouse.lLastX = put[0]; r.data.mouse.lLastY = put[1];
    }
    std::memcpy(data, &r, need);
    return need;
}

__declspec(noinline) UINT WINAPI raw_data(HRAWINPUT h, UINT command, LPVOID data, PUINT size, UINT header) {
    const void* const caller = _ReturnAddress();
    const bool itself = observer::reading() || g_reshade.holds(caller) || g_dinput.holds(caller);
    if (own_handle(h)) {
        if (itself) { SetLastError(ERROR_INVALID_HANDLE); return UINT(-1); }
        return answer_own(h, command, data, size);
    }
    const UINT n = g_raw_data(h, command, data, size, header);
    if (itself || !g_live.load(std::memory_order_acquire) || command != RID_INPUT || !data || n == UINT(-1) || n < sizeof(RAWINPUTHEADER)) return n;
    auto& r = *static_cast<RAWINPUT*>(data);
    if (r.header.dwType != RIM_TYPEMOUSE || n < sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE)) return n;
    const DWORD error = GetLastError();
    {
        game_cost::Scope cost(game_cost::kCameraInput);
        std::lock_guard lock(g_mutex);
        const LONG64 now = qpc();
        if (r.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) g_absolute = now;
        else {
            g_device = r.header.hDevice;
            long put[2];
            if (give(h, now, r.data.mouse, put)) { r.data.mouse.lLastX += put[0]; r.data.mouse.lLastY += put[1]; }
        }
    }
    SetLastError(error);
    return n;
}

// --- raw input, buffered ---
LONG64 g_made_up = 0;  // when a report was last made up for a read that had none: a game that reads until there are none must come to an end
bool may_make_up(LONG64 now) { return since(g_made_up, now) > 0.002; }

UINT WINAPI raw_buffer(PRAWINPUT data, PUINT size, UINT header) {
    const UINT room = size ? *size : 0;
    const UINT n = g_raw_buffer(data, size, header);
    if (!g_live.load(std::memory_order_acquire) || !size || n == UINT(-1) || header != sizeof(RAWINPUTHEADER)) return n;
    const DWORD error = GetLastError();
    std::lock_guard lock(g_mutex);
    const LONG64 now = qpc();
    if (!data) {  // (how much room is needed: some, where there is something to take back)
        if (*size == 0 && g_kind == kKindBuffer && !g_books.settled() && may_make_up(now)) *size = sizeof(RAWINPUT);
        SetLastError(error);
        return n;
    }
    RAWINPUT* first = nullptr;
    RAWINPUT* at = data;
    long x = 0, y = 0;
    unsigned down = 0, up = 0;
    for (UINT i = 0; i < n; ++i, at = NEXTRAWINPUTBLOCK(at)) {
        if (at->header.dwType != RIM_TYPEMOUSE) continue;
        if (at->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) { g_absolute = now; continue; }
        if (!first) first = at;
        g_device = at->header.hDevice;
        x += at->data.mouse.lLastX; y += at->data.mouse.lLastY;
        const unsigned pressed = at->data.mouse.usButtonFlags & 0x155, let_go = (at->data.mouse.usButtonFlags & 0x2AA) >> 1;
        down |= pressed; up = (up & ~pressed) | let_go;  // (as the last report leaves them)
    }
    long put[2];
    plan_read(kKindBuffer, now, x, y, down, up, put);
    if (put[0] || put[1]) {
        if (first) { first->data.mouse.lLastX += put[0]; first->data.mouse.lLastY += put[1]; }  // (the first: before any button's report)
        else if (n == 0 && room >= sizeof(RAWINPUT) && may_make_up(now)) {
            *data = {};
            data->header.dwType = RIM_TYPEMOUSE; data->header.dwSize = sizeof(RAWINPUT); data->header.hDevice = g_device;
            data->data.mouse.lLastX = put[0]; data->data.mouse.lLastY = put[1];
            g_made_up = now;
            handed(now, x, y, put);
            SetLastError(error);
            return 1;
        } else put[0] = put[1] = 0;  // (no room: at a later read)
    }
    handed(now, x, y, put);
    SetLastError(error);
    return n;
}

// --- DirectInput 8 ---
using StateFn = HRESULT(STDMETHODCALLTYPE*)(void* self, DWORD cb, void* data);
using DataFn = HRESULT(STDMETHODCALLTYPE*)(void* self, DWORD cb, DIDEVICEOBJECTDATA* od, DWORD* inout, DWORD flags);
using CapsFn = HRESULT(STDMETHODCALLTYPE*)(void* self, DIDEVCAPS* caps);
using PropertyFn = HRESULT(STDMETHODCALLTYPE*)(void* self, REFGUID prop, DIPROPHEADER* header);
constexpr int kSlotCaps = 3, kSlotProperty = 5, kSlotState = 9, kSlotData = 10;  // (IDirectInputDevice8)
struct Table { void** table = nullptr; StateFn state = nullptr; DataFn data = nullptr; };
Table g_tables[2];  // (the A and the W devices')
std::atomic<int> g_table_count{0};
const Table* table_of(void* self) {
    void** const t = *static_cast<void***>(self);
    for (int i = 0, n = g_table_count.load(std::memory_order_acquire); i < n; ++i) if (g_tables[i].table == t) return &g_tables[i];
    return nullptr;
}
bool is_mouse(void* self) {  // (its axes giving movement, the default; asked each time, as xray_input.cpp does)
    void** const vt = *static_cast<void***>(self);
    DIDEVCAPS caps{};
    caps.dwSize = sizeof(caps);
    if (FAILED(reinterpret_cast<CapsFn>(vt[kSlotCaps])(self, &caps)) || GET_DIDEVICE_TYPE(caps.dwDevType) != DI8DEVTYPE_MOUSE) return false;
    DIPROPDWORD mode{};
    mode.diph.dwSize = sizeof(mode);
    mode.diph.dwHeaderSize = sizeof(DIPROPHEADER);
    mode.diph.dwHow = DIPH_DEVICE;
    return SUCCEEDED(reinterpret_cast<PropertyFn>(vt[kSlotProperty])(self, DIPROP_AXISMODE, &mode.diph)) && mode.dwData == DIPROPAXISMODE_REL;
}

HRESULT STDMETHODCALLTYPE device_state(void* self, DWORD cb, void* data) {
    const Table* const t = table_of(self);
    if (!t) return DIERR_GENERIC;
    const HRESULT hr = t->state(self, cb, data);
    if (hr != DI_OK || !data || (cb != sizeof(DIMOUSESTATE) && cb != sizeof(DIMOUSESTATE2)) || !g_live.load(std::memory_order_acquire) || !is_mouse(self)) return hr;
    game_cost::Scope cost(game_cost::kCameraInput);
    std::lock_guard lock(g_mutex);
    const LONG64 now = qpc();
    auto& m = *static_cast<DIMOUSESTATE*>(data);
    unsigned down = 0;
    for (int i = 0; i < 4; ++i) if (m.rgbButtons[i] & 0x80) down |= 1u << (2 * i);
    long put[2];
    const long x = m.lX, y = m.lY;
    plan_read(kKindDirectInput, now, x, y, down, 0x55 & ~down, put);
    m.lX += put[0]; m.lY += put[1];
    handed(now, x, y, put);
    return hr;
}

HRESULT STDMETHODCALLTYPE device_data(void* self, DWORD cb, DIDEVICEOBJECTDATA* od, DWORD* inout, DWORD flags) {
    const Table* const t = table_of(self);
    if (!t) return DIERR_GENERIC;
    const DWORD room = inout ? *inout : 0;
    const HRESULT hr = t->data(self, cb, od, inout, flags);
    if ((hr != DI_OK && hr != DI_BUFFEROVERFLOW) || !od || !inout || (flags & DIGDD_PEEK) || cb < sizeof(DIDEVICEOBJECTDATA) || room == INFINITE ||
        !g_live.load(std::memory_order_acquire) || !is_mouse(self)) return hr;
    game_cost::Scope cost(game_cost::kCameraInput);
    std::lock_guard lock(g_mutex);
    const LONG64 now = qpc();
    const auto at = [&](DWORD i) { return reinterpret_cast<DIDEVICEOBJECTDATA*>(reinterpret_cast<std::uint8_t*>(od) + std::size_t(i) * cb); };
    const DWORD kAxis[2] = {DIMOFS_X, DIMOFS_Y};
    long hand[2] = {};
    unsigned down = 0, up = 0;
    for (DWORD i = 0; i < *inout; ++i) {
        const DWORD ofs = at(i)->dwOfs;
        for (int a = 0; a < 2; ++a) if (ofs == kAxis[a]) hand[a] += LONG(at(i)->dwData);
        if (ofs >= DIMOFS_BUTTON0 && ofs < DIMOFS_BUTTON0 + 8) {
            const unsigned button = 1u << (2 * (ofs - DIMOFS_BUTTON0));
            if (at(i)->dwData & 0x80) { down |= button; up &= ~button; } else up |= button;  // (as the last record leaves it)
        }
    }
    long put[2];
    plan_read(kKindDirectInput, now, hand[0], hand[1], down, up, put);
    // Into the axis' first record, if that is before any button's; else one put before all the others: the game has the movement when it comes
    // to the button. (No room for one: into a later record of the axis, and with none of those at a later read.)
    const bool none = *inout == 0;
    if (none && (put[0] || put[1]) && !may_make_up(now)) put[0] = put[1] = 0;
    for (int a = 1; a >= 0; --a) {
        if (!put[a]) continue;
        DWORD i = 0, buttons = 0;
        while (i < *inout && at(i)->dwOfs != kAxis[a]) { buttons += at(i)->dwOfs >= DIMOFS_BUTTON0 && at(i)->dwOfs < DIMOFS_BUTTON0 + 8; ++i; }
        if (i < *inout && (!buttons || *inout >= room)) { at(i)->dwData = DWORD(LONG(at(i)->dwData) + put[a]); continue; }
        if (*inout >= room) { put[a] = 0; continue; }  // (no room: at a later read)
        std::memmove(at(1), at(0), std::size_t(*inout) * cb);
        const DWORD stamp = *inout ? at(1)->dwTimeStamp : GetTickCount(), sequence = *inout ? at(1)->dwSequence : 0;
        std::memset(at(0), 0, cb);
        at(0)->dwOfs = kAxis[a]; at(0)->dwData = DWORD(LONG(put[a])); at(0)->dwTimeStamp = stamp; at(0)->dwSequence = sequence;
        ++*inout;
    }
    if (none && *inout) g_made_up = now;
    handed(now, hand[0], hand[1], put);
    return hr;
}

bool patch(void** table, int slot, void* hook) {
    DWORD protect = 0;
    if (!VirtualProtect(&table[slot], sizeof(void*), PAGE_EXECUTE_READWRITE, &protect)) return false;
    InterlockedExchangePointer(&table[slot], hook);
    VirtualProtect(&table[slot], sizeof(void*), protect, &protect);
    return true;
}
void take_table(void** table) {
    const int n = g_table_count.load();
    for (int i = 0; i < n; ++i) if (g_tables[i].table == table) return;
    if (n >= 2) return;
    // (X-Ray's adapter patches the same slot, before or after: whichever is second calls the first)
    g_tables[n] = {table, reinterpret_cast<StateFn>(table[kSlotState]), reinterpret_cast<DataFn>(table[kSlotData])};
    g_table_count.store(n + 1, std::memory_order_release);  // (known before the hooks can be reached)
    patch(table, kSlotState, reinterpret_cast<void*>(&device_state));
    patch(table, kSlotData, reinterpret_cast<void*>(&device_data));
}
template <class Input, class Device>
void take_devices(HMODULE dinput, REFIID id) {
    using CreateFn = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    const auto create = reinterpret_cast<CreateFn>(GetProcAddress(dinput, "DirectInput8Create"));
    Input* di = nullptr;
    if (!create || FAILED(create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, id, reinterpret_cast<void**>(&di), nullptr)) || !di) return;
    Device* device = nullptr;
    if (SUCCEEDED(di->CreateDevice(GUID_SysMouse, &device, nullptr)) && device) { take_table(*reinterpret_cast<void***>(device)); device->Release(); }
    di->Release();
}

// --- keeping up ---
// The modules in the process: an anti-cheat, and whose reads are not the game's.
bool look_at_modules() {
    HMODULE modules[1024];
    DWORD bytes = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &bytes)) return true;
    Range reshade, dinput;
    for (DWORD i = 0; i < std::min<DWORD>(bytes / sizeof(HMODULE), 1024); ++i) {
        wchar_t path[MAX_PATH] = L"";
        if (!GetModuleFileNameW(modules[i], path, MAX_PATH)) continue;
        const wchar_t* const slash = wcsrchr(path, L'\\');
        const wchar_t* const name = slash ? slash + 1 : path;
        if (anti_cheat(name)) return false;
        if (GetProcAddress(modules[i], "ReShadeRegisterAddon")) reshade = range_of(modules[i]);
        if (!_wcsicmp(name, L"dinput8.dll")) dinput = range_of(modules[i]);
    }
    std::lock_guard lock(g_mutex);
    g_reshade = reshade; g_dinput = dinput;
    return true;
}
void say(const char* what, const char* more = "", const char* why = "") {
    char text[300];
    std::snprintf(text, sizeof(text), "LARR: mouse lead (trial) - %s%s%s%s", what, more, *why ? ": " : "", why);
    diag_log(reshade::log::level::info, text);
}
void latch(LONG why) {
    std::lock_guard lock(g_mutex);
    if (g_latched == kOn) g_latched = why;
}
const char* install_raw() {
    const HMODULE user = GetModuleHandleW(L"user32.dll");
    if (!user || !g_data_hook.install(reinterpret_cast<void*>(GetProcAddress(user, "GetRawInputData")), reinterpret_cast<void*>(&raw_data))) return "GetRawInputData";
    g_raw_data = reinterpret_cast<RawDataFn>(g_data_hook.original());
    void* const buffer = reinterpret_cast<void*>(GetProcAddress(user, "GetRawInputBuffer"));
    // (Only user32's own: with nothing waiting it answers without the call below it, and what is lent could not be taken back after a stop.)
    if (!g_buffer_hook.install(buffer, reinterpret_cast<void*>(&raw_buffer))) return "GetRawInputBuffer";
    g_raw_buffer = reinterpret_cast<RawBufferFn>(g_buffer_hook.original());
    return nullptr;
}

// Takes back what a message-by-message game still holds as the mouse rests, and says how things stand.
DWORD WINAPI keep_up(void*) {
    const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    ULONGLONG modules_at = GetTickCount64();
    LONG said = -1, said_kind = -1;
    LONG64 raw_seen = 0, raw_moved_at = 0;
    for (;;) {
        const bool live = g_live.load(std::memory_order_acquire);
        LARGE_INTEGER due;
        due.QuadPart = live ? -10000 : -500000;  // (1 ms; 50 while nothing is to be done)
        if (!timer || !SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) || WaitForSingleObject(timer, 1000) != WAIT_OBJECT_0) Sleep(1);
        if (!live) continue;
        if (GetTickCount64() - modules_at > 2000) {
            modules_at = GetTickCount64();
            if (!look_at_modules()) latch(kAntiCheat);
        }
        HWND window = nullptr;
        LPARAM handle = 0;
        LONG why = kOff, kind = kKindNone;
        {
            std::lock_guard lock(g_mutex);
            Channel* const c = g_channel.load(std::memory_order_relaxed);
            const LONG64 now = qpc();
            long target[2], change[2];
            why = target_now(now, 0, 0, target);
            g_books.plan(target, change);
            kind = g_kind;
            const bool lent = !g_books.settled(), overlay = g_shared && g_shared->overlay_open, front = in_front();
            if (lent && g_kind == kKindMessages && (change[0] || change[1]) && since(g_read, now) > 0.002 && !overlay && front && g_window && since(g_posted, now) > 0.1) {
                g_posted = now;
                window = g_window;
                handle = LPARAM(kOwnMark | ++g_serial);
                InterlockedIncrement64(&c->own_reports);
            }
            // (lent, and not read for half a second: this game reads only as the mouse moves, or drops our message)
            if (!lent || overlay || !front) g_untaken = 0;
            else if (since(g_read, now) > 0.5 && ++g_untaken > 1000) { g_not_taken = now; g_untaken = 0; }
            // (the hand moves and no read this could use brings it)
            if (g_shared && g_shared->feed.raw_count != raw_seen) { raw_seen = g_shared->feed.raw_count; raw_moved_at = now; }
            // (while a menu, another window or a free cursor has the mouse the game need not read it: that says nothing)
            static LONG64 unread_since = 0;
            if (why == kMenu || why == kNotFront || why == kNotFollowing) unread_since = 0, raw_moved_at = 0;
            else if (why != kOff && why != kAntiCheat && why != kHookFailed) {
                bool read = false;
                for (const LONG64 at : g_moved) read |= at && since(at, now) < 3;
                if (read || since(raw_moved_at, now) > 0.5) unread_since = 0;
                else if (!unread_since) unread_since = now;
                if (unread_since && since(unread_since, now) > 1.5) why = kNoRead;
            }
            InterlockedExchange(&c->state, why);
            InterlockedExchange(&c->kind, kind);
        }
        if (window) PostMessageW(window, WM_INPUT, RIM_INPUT, handle);
        if (why != said && why != kButton && (said != kOn || why != kNotFollowing)) { say(reason_text(why)); said = why; }
        if (kind != said_kind) { say("the game reads its mouse by ", kind_text(kind)); said_kind = kind; }
    }
}

bool g_started = false, g_watching = false;
ULONGLONG g_looked = 0;

}  // namespace

Channel* channel() {
    if (Channel* const c = g_channel.load(std::memory_order_acquire)) return c;
    std::lock_guard lock(g_mutex);
    if (Channel* const c = g_channel.load(std::memory_order_acquire)) return c;
    const HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Channel), mouselead::map_name(GetCurrentProcessId()).c_str());
    if (!map) return nullptr;
    const bool existed = GetLastError() == ERROR_ALREADY_EXISTS;
    auto* const c = static_cast<Channel*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Channel)));
    if (!c) { CloseHandle(map); return nullptr; }
    if (!existed || c->magic != mouselead::kMagic || c->version != mouselead::kVersion) {
        std::memset(c, 0, sizeof(Channel));
        c->most_ms = 0;
        c->state = kOff;
        c->version = mouselead::kVersion;
        MemoryBarrier();
        c->magic = mouselead::kMagic;
    }
    g_channel.store(c, std::memory_order_release);  // (the mapping is kept open for the process's life)
    return c;
}

void set(bool on, float most_ms) {
    Channel* const c = channel();
    if (!c) return;
    c->most_ms = std::isfinite(most_ms) && most_ms > 0 ? std::clamp(most_ms, 1.0f, kMostAheadLimit) : 0.0f;
    InterlockedExchange(&c->wanted, on ? 1 : 0);
}

void present(const Present& p) {
    Channel* const c = g_channel.load(std::memory_order_acquire);
    if (!c) return;
    if (!c->wanted) {
        if (!g_started) return;
        std::lock_guard lock(g_mutex);
        g_present = p;
        if (done(qpc())) { g_live.store(false, std::memory_order_release); InterlockedExchange(&c->state, kOff); }
        else return;
        if (g_watching) { observer::remove(); g_watching = false; g_looked = 0; }
        return;
    }
    {
        std::lock_guard lock(g_mutex);
        g_shared = p.shared;
        g_present = p;
    }
    if (!g_started) {
        g_started = true;
        // (an anti-cheat first: with one there nothing is put in at all)
        if (!look_at_modules()) { latch(kAntiCheat); InterlockedExchange(&c->state, kAntiCheat); say(reason_text(kAntiCheat)); return; }
        observer::set_listener(&on_message);
        if (const char* const failed = install_raw()) { latch(kHookFailed); say("could not reach ", failed, (g_data_hook.installed() ? g_buffer_hook : g_data_hook).error().c_str()); }
        if (const HANDLE thread = CreateThread(nullptr, 0, keep_up, nullptr, 0, nullptr)) CloseHandle(thread);
        else latch(kHookFailed);
        if (g_latched != kHookFailed) say("on: the game's own mouse reads are changed from here on");
    }
    if (g_latched == kAntiCheat) { InterlockedExchange(&c->state, kAntiCheat); return; }
    g_live.store(true, std::memory_order_release);
    if (GetTickCount64() - g_looked < 1000) return;
    g_looked = GetTickCount64();
    if (const HMODULE dinput = GetModuleHandleW(L"dinput8.dll"); dinput && !g_table_count.load()) {
        take_devices<IDirectInput8W, IDirectInputDevice8W>(dinput, IID_IDirectInput8W);
        take_devices<IDirectInput8A, IDirectInputDevice8A>(dinput, IID_IDirectInput8A);
    }
    // (the hook on the game's message thread tells one message from the next, and gives the presenter each report as it comes)
    if (!p.adapter_mouse && !g_watching) { observer::install(); g_watching = true; }
}

void shutdown() {
    Channel* const c = g_channel.load(std::memory_order_acquire);
    if (c) InterlockedExchange(&c->wanted, 0);
    std::lock_guard lock(g_mutex);
    g_shared = nullptr;
    if (g_books.settled()) g_live.store(false, std::memory_order_release);
}

void set_bench(bool on) { g_bench.store(on, std::memory_order_relaxed); }

}  // namespace fw::mouse_lead
