#pragma once
// Diagnostics, Direct3D 11: which constants the first-person draws take the camera from (E099: in Fallout 4 the hands and weapon are posed for
// the game's own view and drawn through the turned one, so they jump by every change of the turn).
//
// With each of the panel's timed captures: of the next kFrames game frames, the vertex constant buffers of a few draws of
// each kind (first-person or not, with a pixel shader or not, by vertex shader), with the frame's camera as the game had it and as it was
// turned, to FrameWarp\captures\constants_<n>.bin. Reads only: copies into buffers of its own. Costs one flag a draw while nothing is recorded.
#include <atomic>
#include <cstdint>
#include <string>

namespace fw::constants_probe {
constexpr int kFrames = 4;        // (consecutive: a frame's constants also hold the camera of the one before)
constexpr int kEach = 2;          // draws of a kind a frame
constexpr int kMostDraws = 96;    // ...and of all kinds

inline std::atomic<bool> g_recording{false};
struct Camera { float game[12], shown[12], at[3], frustum[6]; };

void press();                                                                // the frames after this present
void draw(std::uint64_t context, std::uint32_t vertices);                    // ID3D11DeviceContext*, about to draw; only while g_recording
bool on_present(std::uint64_t context, const std::wstring& folder, std::string& said);  // true: a file written, or not - `said`
// (inline: the adapters' tests link no Direct3D)
inline std::atomic<const Camera*> g_camera{nullptr};
inline void camera(const float* game, const float* shown, const float* at, const float* frustum) {  // the game's thread, at its present
    if (!g_recording.load(std::memory_order_relaxed)) return;
    static Camera kept[2];
    static int next = 0;
    Camera& c = kept[next ^= 1];
    for (int i = 0; i < 12; ++i) { c.game[i] = game[i]; c.shown[i] = shown[i]; }
    for (int i = 0; i < 3; ++i) c.at[i] = at[i];
    for (int i = 0; i < 6; ++i) c.frustum[i] = frustum[i];
    g_camera.store(&c, std::memory_order_release);
}
}  // namespace fw::constants_probe
