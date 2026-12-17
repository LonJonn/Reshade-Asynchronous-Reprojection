// CPU-only historical probe. Input in QPC order: M qpc dx dy for each
// raw report, V render_qpc read_qpc unread_x unread_y for a view decision.
// Keep the production decision functions here and scoring outside the product.
#include "shared/input_feed.hpp"
#include <iostream>

int main() {
    using namespace fw;
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);
    PredictFeed f{};
    f.ok = f.pitch_ok = 1;
    Settings s{};
    s.enabled = 1;
    s.predict_strength = 1;
    s.predict_horizon_ms = 30;
    std::int64_t freq = 0, now = 0, previous = 0;
    if (!(std::cin >> freq) || freq < 1000) return 1;
    char type;
    while (std::cin >> type) {
        if (!(std::cin >> now) || now < previous) return 2;
        previous = now;
        if (type == 'M') {
            MouseEvent e{now};
            if (!(std::cin >> e.dx >> e.dy)) return 3;
            const auto n = f.raw_count;
            f.raw[n % PredictFeed::kRing] = e;
            f.raw_count = n + 1;
            continue;
        }
        std::int64_t read = 0;
        double unread[2];
        if (type != 'V' || !(std::cin >> read >> unread[0] >> unread[1])) return 4;
        f.published_qpc = now;
        for (int i = 0; i < 3; ++i) {
            s.predict_camera = i == 0 ? kCameraLate : kCameraPredict;
            s.predict_report_times = i == 2;
            LONG reason = kFeedOff;
            double target[2];
            if (!view_target(f, s, false, true, now, read, freq, unread, target, reason) || reason != kFeedOn) return 5;
            std::cout << std::lround(target[0]) << ' ' << std::lround(target[1]) << (i == 2 ? '\n' : ' ');
        }
    }
    return std::cin.eof() ? 0 : 6;
}
