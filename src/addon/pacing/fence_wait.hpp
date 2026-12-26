#pragma once
#include <windows.h>
#include <cstdint>

namespace fw {

// Waits until the fence (ID3D12Fence, ID3D11Fence) has reached the value: S_OK reached, S_FALSE not within `ms`, else the fence's error.
// The event of a wait given up still fires later, into the next wait on it. Believed, it ends that wait a frame early and leaves its own
// event behind for the one after, for the rest of the session (E087) - so only the fence's own value counts.
template <class Fence>
HRESULT fence_wait(Fence* fence, std::uint64_t value, HANDLE event, DWORD ms) {
    if (fence->GetCompletedValue() >= value) return S_OK;
    const HRESULT hr = fence->SetEventOnCompletion(value, event);
    if (FAILED(hr)) return hr;
    const ULONGLONG until = GetTickCount64() + ms;
    for (;;) {
        const ULONGLONG now = GetTickCount64();
        const DWORD result = WaitForSingleObject(event, now < until ? DWORD(until - now) : 0);
        if (fence->GetCompletedValue() >= value) return S_OK;
        if (result != WAIT_OBJECT_0) return S_FALSE;
    }
}

}  // namespace fw
