#pragma once
// The last while of play, kept in memory and written out where LARR's watch over itself finds a fault (camera/self_check.hpp, E146), also without
// detailed diagnostics: logs/self_check/<time>/ with why.txt and outputs.csv and sources.csv, columns named as in the detailed recordings, so
// that the same tools read them. The camera in outputs.csv is the one LARR thought right. Where the picture itself was wrong (E149,
// detect/light_check.hpp) also picture.bmp: as shown, as the game had it, how far apart.
#include "presenter/app/watch_files.hpp"
#include "presenter/camera/pose.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <windows.h>

namespace fw::presenter {

class FaultRecord {
public:
    static constexpr std::size_t kRefreshes = 12000, kImages = 4000;  // (50 s at 240 Hz and at 80 frames/s; 1.5 MB)
    static constexpr int kMost = 5, kKept = 10;  // (written in one run; folders kept)

    void image(std::uint64_t frame, std::int64_t qpc, const CameraBasis& c, bool cut) { put(images_, kImages, image_at_, Image{frame, qpc, c, cut}); }
    void refresh(std::int64_t qpc, std::uint64_t frame, const CameraBasis& c, int mode, bool fallen) {
        put(refreshes_, kRefreshes, refresh_at_, Refresh{qpc, frame, {c.pos.x, c.pos.y, c.pos.z}, {float(c.fwd.x), float(c.fwd.y), float(c.fwd.z)}, std::int8_t(mode), fallen});
    }
    // Written by a thread of its own: a text of a megabyte is no work for the refresh loop.
    void write(const std::filesystem::path& logs, std::string why, WatchPicture picture = {}) {
        if (written_ >= kMost || (busy_ && !busy_->load())) return;
        ++written_;
        busy_ = std::make_shared<std::atomic<bool>>(false);
        std::thread([logs, why = std::move(why), picture = std::move(picture), done = busy_, images = in_order(images_, image_at_), refreshes = in_order(refreshes_, refresh_at_)] {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            save(logs / L"self_check", why, picture, images, refreshes);
            done->store(true);
        }).detach();
    }

private:
    struct Image { std::uint64_t frame; std::int64_t qpc; CameraBasis c; bool cut; };
    struct Refresh { std::int64_t qpc; std::uint64_t frame; double pos[3]; float look[3]; std::int8_t mode; bool fallen; };
    template <typename T> static void put(std::vector<T>& v, std::size_t most, std::size_t& at, const T& x) {
        if (v.size() < most) { v.reserve(most); v.push_back(x); } else { v[at] = x; at = (at + 1) % most; }
    }
    template <typename T> static std::vector<T> in_order(std::vector<T> v, std::size_t at) { std::rotate(v.begin(), v.begin() + std::ptrdiff_t(at), v.end()); return v; }
    static void save(const std::filesystem::path& root, const std::string& why, const WatchPicture& picture, const std::vector<Image>& images, const std::vector<Refresh>& refreshes) {
        namespace fs = std::filesystem;
        std::error_code ec;
        SYSTEMTIME t; GetLocalTime(&t);
        wchar_t name[32];
        std::swprintf(name, 32, L"%04d%02d%02d-%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        const fs::path dir = root / name;
        if (!fs::create_directories(dir, ec)) return;
        if (FILE* f = _wfsopen((dir / L"why.txt").c_str(), L"w", _SH_DENYWR)) { std::fputs(why.c_str(), f); std::fclose(f); }
        if (const auto bytes = watch_bitmap(picture); !bytes.empty())
            if (FILE* f = _wfsopen((dir / L"picture.bmp").c_str(), L"wb", _SH_DENYWR)) { std::fwrite(bytes.data(), 1, bytes.size(), f); std::fclose(f); }
        if (FILE* f = _wfsopen((dir / L"sources.csv").c_str(), L"w", _SH_DENYWR)) {
            std::fputs("frame,qpc_ingest,px,py,pz,fx,fy,fz,ux,uy,uz,rx,ry,rz,reset\n", f);
            for (const Image& i : images)
                std::fprintf(f, "%llu,%lld,%.4f,%.4f,%.4f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%d\n", static_cast<unsigned long long>(i.frame), static_cast<long long>(i.qpc), i.c.pos.x, i.c.pos.y,
                             i.c.pos.z, i.c.fwd.x, i.c.fwd.y, i.c.fwd.z, i.c.up.x, i.c.up.y, i.c.up.z, i.c.right.x, i.c.right.y, i.c.right.z, int(i.cut));
            std::fclose(f);
        }
        if (FILE* f = _wfsopen((dir / L"outputs.csv").c_str(), L"w", _SH_DENYWR)) {
            std::fputs("qpc,source_frame,warped,cam_x,cam_y,cam_z,cam_fx,cam_fy,cam_fz,auto_mode,self_check\n", f);
            for (const Refresh& r : refreshes)
                std::fprintf(f, "%lld,%llu,1,%.4f,%.4f,%.4f,%.6f,%.6f,%.6f,%d,%d\n", static_cast<long long>(r.qpc), static_cast<unsigned long long>(r.frame), r.pos[0], r.pos[1], r.pos[2],
                             r.look[0], r.look[1], r.look[2], int(r.mode), int(r.fallen));
            std::fclose(f);
        }
        // (the oldest go: only folders named as these are)
        std::vector<fs::path> old;
        for (const auto& e : fs::directory_iterator(root, ec))
            if (e.is_directory(ec) && e.path().filename().native().size() == 15 && fs::exists(e.path() / L"why.txt", ec)) old.push_back(e.path());
        std::sort(old.begin(), old.end());
        for (std::size_t k = 0; k + kKept < old.size(); ++k) fs::remove_all(old[k], ec);
    }
    std::vector<Image> images_;
    std::vector<Refresh> refreshes_;
    std::size_t image_at_ = 0, refresh_at_ = 0;
    int written_ = 0;
    std::shared_ptr<std::atomic<bool>> busy_;
};

}  // namespace fw::presenter
