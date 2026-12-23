// CPU-only historical probe. Input in QPC order: M qpc dx dy for each
// raw report, optional H qpc auto_mode horizon_ms to update Settings::auto_prediction
// and Settings::predict_horizon_ms, V render_qpc read_qpc unread_x unread_y for a view decision.
// Keep the production decision functions here and scoring outside the product.
// Output per decision, three columns as Research's evaluator reads them: late (the measured counts alone - the predictive view
// with strength 0, what a frame without a forecast renders since E020 retired the Late view choice), fixed (the speed over the
// last 16 ms - retired from the product, kept here for comparison) and report (the product: speed from the reports' times).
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
        if (type == 'H') {
            std::uint32_t auto_mode = 0;
            float horizon_ms = 0;
            if (!(std::cin >> auto_mode >> horizon_ms)) return 7;
            s.auto_prediction = auto_mode;
            s.predict_horizon_ms = horizon_ms;
            continue;
        }
        std::int64_t read = 0;
        double unread[2];
        if (type != 'V' || !(std::cin >> read >> unread[0] >> unread[1])) return 4;
        f.published_qpc = now;
        s.predict_camera = kCameraPredict;
        for (int i = 0; i < 3; ++i) {
            s.predict_strength = i == 0 ? 0.0f : 1.0f;
            LONG reason = kFeedOff;
            double target[2];
            if (!view_target(f, s, false, true, now, read, freq, unread, target, reason, nullptr, i == 1) || reason != kFeedOn) return 5;
            std::cout << std::lround(target[0]) << ' ' << std::lround(target[1]) << (i == 2 ? '\n' : ' ');
        }
    }
    return std::cin.eof() ? 0 : 6;
}
