// LARR's watch over itself (E146): the plain camera it falls back on, when it does and when not, the weapon's, and the recording of it.
#include "presenter/app/fault_record.hpp"
#include "presenter/camera/plain_camera.hpp"
#include "presenter/camera/self_check.hpp"
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>

using namespace fw;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL: %s\n", what);
    ++failures;
}

CameraBasis facing(double yaw, double x = 0, double pitch = 0) {
    CameraBasis c;
    c.fwd = {std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
    c.right = {std::sin(yaw), -std::cos(yaw), 0};
    c.up = cross(c.right, c.fwd);
    c.pos = {x, 0, 0};
    return c;
}

// 60 images a second turning by `rate` rad/s and walking, each `late(n)` s on its way, seen at 240 Hz by both cameras. own(yaw, k): what LARR's own
// camera makes of the k-th refresh. Returns whether LARR distrusted it, by the end.
bool watched(double seconds, const std::function<double(int)>& late, const std::function<double(double, int)>& own, SelfCheck& check, int response = 6, double from = 100, double rate = 2) {
    PlainCamera plain;
    int n = 0, shown = -1;
    for (int k = 0; k < int(seconds * 240); ++k) {
        const double t = from + k / 240.0;
        while (from + (n + 1) / 60.0 + late(n + 1) <= t) {
            ++n;
            plain.image(std::uint64_t(n), t, facing(n * rate / 60, n * rate / 20), false);
            shown = n;
        }
        if (shown < 1 || !plain.ready()) continue;
        const double at = rate * own((t - from) - 0.03, k);
        check.refresh(t, std::uint64_t(shown), response, facing(at, at * 3), plain.at(t, {0, 0, 1}).camera, facing(0, shown * rate / 20).pos);
    }
    return check.fallen();
}
double on_time(int) { return 0.02; }
double right(double yaw, int) { return yaw; }
double jumps(double yaw, int k) { return yaw - (k % 4) * 0.5 / 240; }  // (each image too slow, then a jump to the next: E144)

void the_plain_camera() {
    PlainCamera plain;
    double last = 0, least = 1e9, most = 0, behind = 0;
    int n = 0;
    for (int k = 0; k < 240 * 12; ++k) {
        const double t = k / 240.0;
        // (up to a third of a frame late, by turns)
        while ((n + 1) / 60.0 + 0.02 + (((n + 1) * 7) % 5) * 0.0012 <= t) { ++n; plain.image(std::uint64_t(n), t, facing(n / 60.0, n), false); }
        if (!plain.ready()) continue;
        const Prediction p = plain.at(t, {0, 0, 1});
        const double yaw = std::atan2(p.camera.fwd.y, p.camera.fwd.x), step = std::remainder(yaw - last, 6.283185307);
        last = yaw;
        if (t < 5) continue;
        least = std::min(least, step); most = std::max(most, step);
        behind = std::max(behind, std::remainder(n / 60.0 - yaw, 6.283185307));
        check(std::fabs(p.yaw + std::remainder(n / 60.0 - yaw, 6.283185307)) < 1e-6 && p.horizon <= 0, "its turn is told from the newest image");
        check(std::fabs(dot(p.camera.fwd, p.camera.up)) < 1e-6 && std::fabs(length(p.camera.right) - 1) < 1e-6 && std::fabs(p.camera.right.x - std::sin(yaw)) < 1e-4, "its axes stay square, and on their side");
    }
    check(least > 0.7 / 240 && most < 1.3 / 240, "the plain camera turns evenly where images come unevenly");
    check(behind < 1.6 / 60, "...no more than a frame and a half behind the newest");
    // a cut, a pause, an image twice
    plain.image(5000, 12.1, facing(2, 900), true);
    check(!(plain.at(12.11, {0, 0, 1}).camera.pos.x < 899), "nothing is glided through over a cut");
    plain.image(5000, 12.12, facing(3, 0), false);
    check(plain.at(12.13, {0, 0, 1}).camera.pos.x > 899, "the same image again is no new one");
    // half a turn between two images: any camera, but a number
    const CameraBasis half = PlainCamera::between(facing(0), facing(3.14159265), 0.5);
    check(std::isfinite(length(half.fwd)) && std::isfinite(length(half.up)), "half a turn at once is still a number");
}

void when_it_steps_in() {
    { SelfCheck c; check(!watched(60, on_time, right, c), "a sound camera is left alone"); check(c.said().empty(), "...and nothing said"); }
    {
        SelfCheck c;
        check(watched(20, on_time, jumps, c), "images that begin with a jump are noticed within some seconds of turning");
        const std::string said = c.said();
        check(said.rfind("self-check: ", 0) == 0 && c.said().empty() && c.falls() == 1, "...said once");
        check(watched(30, on_time, jumps, c, 6, 200), "it stays while the fault does");
        check(!watched(30, on_time, right, c, 6, 300), "...and goes when it is over");
        check(!c.said().empty(), "...which is said");
        check(watched(30, on_time, jumps, c, 6, 400) && watched(25, on_time, right, c, 6, 500), "a second time it stays away for longer");
        check(!watched(5, on_time, right, c, 5, 600), "another response starts anew");
    }
    // the game itself: no fault of LARR's
    { SelfCheck c; check(!watched(8, on_time, jumps, c), "nothing is judged in the first seconds"); }
    { SelfCheck c; check(!watched(60, on_time, jumps, c, 6, 100, 0), "a view that rests is not judged"); }
    {   // the hand wavers by half its speed, five times a second: both cameras show that
        SelfCheck c;
        PlainCamera plain;
        const auto hand = [](double t) { return 1.5 * t + 0.025 * std::sin(31.4 * t); };
        for (int k = 0; k < 240 * 40; ++k) {
            const double t = 100 + k / 240.0;
            const std::uint64_t n = std::uint64_t(k / 4 + 1);
            if (k % 4 == 0) plain.image(n, t, facing(hand(t), k * 0.02), false);
            if (plain.ready()) c.refresh(t, n, 5, facing(hand(t), k * 0.02), plain.at(t, {0, 0, 1}).camera, facing(0, (k - k % 4) * 0.02).pos);
        }
        check(!c.fallen(), "a hand that wavers is not put down to LARR");
    }
    {   // a game down to 12 images a second for a while: they leap, whoever shows them
        SelfCheck c;
        watched(20, on_time, right, c);
        PlainCamera plain;
        for (int k = 0; k < 240 * 20; ++k) {
            const double t = 120 + k / 240.0;
            const std::uint64_t n = std::uint64_t(2000 + k / 20);
            const double at = (k - k % 20) / 240.0;
            if (k % 20 == 0) plain.image(n, t, facing(2 * at, 12 * at), false);
            if (plain.ready()) c.refresh(t, n, 6, facing(2 * at, 12 * at), plain.at(t, {0, 0, 1}).camera, facing(0, 12 * at).pos);
        }
        check(!c.fallen(), "a game that all but stands still is not judged");
    }
}

void the_weapon() {
    WeaponCheck w;
    double t = 0;
    const auto lost_and_found = [&](int times, double every) { bool away = false; for (int i = 0; i < times; ++i) { t += every; w.frame(t, true, false); t += 0.1; w.frame(t, false, true); t += 0.1; away = w.frame(t, true, false); } return away; };
    check(!lost_and_found(9, 1), "nine losses in half a minute are ridden out");
    t += 60;
    check(!lost_and_found(40, 4), "...and any number spread over minutes");
    check(!w.frame(t += 1, false, true) && !w.frame(t += 20, true, false), "...and a long one: a wall in the way");
    t += 60;
    check(lost_and_found(10, 1) && w.falls() == 1 && !w.said().empty(), "ten in half a minute are not");
    check(w.frame(t + 100, false, false) && !w.frame(t + 130, false, false), "tried again after two minutes");
    t += 200;
    check(lost_and_found(10, 1) && w.frame(t + 200, false, false) && !w.frame(t + 250, false, false), "...then after four");
}

void the_recording() {
    namespace fs = std::filesystem;
    const fs::path logs = fs::temp_directory_path() / ("larr_self_check_" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(logs / "self_check/20200101-000000");
    std::ofstream(logs / "self_check/20200101-000000/why.txt") << "old";
    for (int i = 1; i < 10; ++i) { const auto d = logs / ("self_check/20200101-00000" + std::to_string(i)); fs::create_directories(d); std::ofstream(d / "why.txt") << "old"; }
    fs::create_directories(logs / "self_check/mine");
    presenter::FaultRecord r;
    const int more = int(presenter::FaultRecord::kRefreshes) + 50;
    for (int i = 0; i < more; ++i) { if (i % 4 == 0) r.image(std::uint64_t(i / 4), i, facing(0.1, i), false); r.refresh(i, std::uint64_t(i / 4), facing(0.2, i), 6, false); }
    r.write(logs, "why it was");
    fs::path made;
    for (int i = 0; i < 200 && made.empty(); ++i) {
        Sleep(50);
        for (const auto& e : fs::directory_iterator(logs / "self_check")) if (e.path().filename().string() > "2021" && e.path().filename() != "mine" && fs::exists(e.path() / "outputs.csv") && !fs::exists(logs / "self_check/20200101-000000")) made = e.path();
    }
    check(!made.empty(), "the recording is written, and the oldest of eleven gone");
    if (!made.empty()) {
        std::ifstream f(made / "outputs.csv");
        std::string head, first, line;
        std::getline(f, head); std::getline(f, first);
        int rows = 1;
        while (std::getline(f, line)) ++rows;
        check(head.rfind("qpc,source_frame,warped,cam_x", 0) == 0 && rows == int(presenter::FaultRecord::kRefreshes) && first.rfind("50,12,1,50.0000", 0) == 0, "the last while of play, in order");
    }
    check(fs::exists(logs / "self_check/mine") && fs::exists(logs / "self_check/20200101-000001"), "nothing else is taken away");
    std::error_code ec;
    fs::remove_all(logs, ec);
}
}  // namespace

int main() {
    the_plain_camera();
    when_it_steps_in();
    the_weapon();
    the_recording();
    std::printf(failures ? "self_check_tests: %d failures\n" : "self_check_tests: ok\n", failures);
    return failures ? 1 : 0;
}
