#pragma once
// A hook in an entry of an engine's function table, taken out and put in again as ReShade unloads and loads the add-on (whose module, and
// all it remembers, stays). `in`: our hook is called for the entry - by the entry itself, or by a tool that hooked it after us.
#include <windows.h>

namespace fw::adapters::toolkit {

inline bool patch(void** entry, void* to, DWORD while_writing = PAGE_READWRITE) {
    DWORD protect = 0;
    if (!VirtualProtect(entry, sizeof(void*), while_writing, &protect)) return false;
    InterlockedExchangePointer(entry, to);
    VirtualProtect(entry, sizeof(void*), protect, &protect);
    return true;
}
// (a hook still called is not put in again: what the entry holds then leads back to it, and it would call itself without end)
template <class Fn> bool put_in(void** entry, Fn ours, Fn& original, bool& in, DWORD while_writing = PAGE_READWRITE) {
    if (in) return true;
    original = reinterpret_cast<Fn>(*entry);  // (before the first call can come through)
    return in = patch(entry, reinterpret_cast<void*>(ours), while_writing);
}
// (only an entry still ours is put back: a tool that hooked it since goes on calling ours, which passes on)
template <class Fn> void put_back(void** entry, Fn ours, Fn original, bool& in, DWORD while_writing = PAGE_READWRITE) {
    if (*entry == reinterpret_cast<void*>(ours) && patch(entry, reinterpret_cast<void*>(original), while_writing)) in = false;
}

}  // namespace fw::adapters::toolkit
