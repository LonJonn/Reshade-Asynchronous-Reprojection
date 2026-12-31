#pragma once
// E149: what the picture watch found, to look at: logs/picture_watch_<n>_<fault>.bmp, only with detailed diagnostics and on this PC alone. Three pictures
// one below the other: what LARR would have shown at the moment of the game's next image, that image, and how far apart they are (bright: far;
// blue: the image before had nothing there). For a person, or a model that can see.
#include "presenter/detect/picture_judge.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>
#include <vector>
#include <windows.h>

namespace fw::presenter {

struct WatchPicture { int w = 0, h = 0; std::vector<std::uint32_t> px; };  // (shown, then real: r, g, b, and in the high byte 1 held, 2 not known)

inline const wchar_t* watch_word(int fault) {
    static const wchar_t* const words[] = {L"none", L"carried", L"stuck", L"too_little", L"too_far"};
    return words[std::clamp(fault, 0, int(PictureJudge::kFaults) - 1)];
}
// The file's bytes (24 bits, from the bottom up).
inline std::vector<std::uint8_t> watch_bitmap(const WatchPicture& p) {
    constexpr int kGap = 4;
    const int height = 3 * p.h + 2 * kGap;
    const std::size_t row = (std::size_t(p.w) * 3 + 3) & ~std::size_t(3), n = std::size_t(p.w) * p.h;
    if (p.w <= 0 || p.h <= 0 || p.px.size() != 2 * n) return {};
    std::vector<std::uint8_t> out(54 + row * height, 255);
    const auto put = [&](std::size_t at, std::uint32_t v, int bytes) { for (int i = 0; i < bytes; ++i) out[at + i] = std::uint8_t(v >> (8 * i)); };
    out[0] = 'B'; out[1] = 'M';
    put(2, std::uint32_t(out.size()), 4); put(6, 0, 4); put(10, 54, 4); put(14, 40, 4); put(18, std::uint32_t(p.w), 4); put(22, std::uint32_t(height), 4);
    put(26, 1, 2); put(28, 24, 2); put(30, 0, 4); put(34, std::uint32_t(row * height), 4); put(38, 2835, 4); put(42, 2835, 4); put(46, 0, 4); put(50, 0, 4);
    for (int part = 0; part < 3; ++part)
        for (int y = 0; y < p.h; ++y) {
            std::uint8_t* o = &out[54 + row * std::size_t(height - 1 - (part * (p.h + kGap) + y))];
            for (int x = 0; x < p.w; ++x, o += 3) {
                const std::size_t i = std::size_t(y) * p.w + x;
                const std::uint32_t a = p.px[i], b = p.px[n + i];
                const bool unknown = (a >> 24) & 2;
                if (part != 1 && unknown) { o[0] = 96; o[1] = 24; o[2] = 24; continue; }
                if (part < 2) { const std::uint32_t c = part ? b : a; o[0] = std::uint8_t(c >> 16); o[1] = std::uint8_t(c >> 8); o[2] = std::uint8_t(c); continue; }
                int d = 0;
                for (int k = 0; k < 24; k += 8) d += std::abs(int((a >> k) & 255) - int((b >> k) & 255));
                o[0] = o[1] = o[2] = std::uint8_t(std::min(d, 255));
            }
        }
    return out;
}
// By a thread of its own: some megabytes are no work for the refresh loop.
inline void write_watch_picture(std::filesystem::path file, WatchPicture p) {
    std::thread([file = std::move(file), p = std::move(p)] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        const auto bytes = watch_bitmap(p);
        if (bytes.empty()) return;
        if (FILE* f = _wfsopen(file.c_str(), L"wb", _SH_DENYWR)) { std::fwrite(bytes.data(), 1, bytes.size(), f); std::fclose(f); }
    }).detach();
}

}  // namespace fw::presenter
