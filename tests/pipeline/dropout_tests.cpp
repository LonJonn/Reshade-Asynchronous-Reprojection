// What is said when a part of the warp is missing in play (shared/dropout.hpp).
#include "shared/dropout.hpp"
#include <cstdio>
#include <cstring>
#include <vector>

static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

using fw::Dropout;
struct Play {
    Dropout part{"the camera"};
    double t = 100;
    std::vector<std::string> said;
    void run(double seconds, Dropout::State s, const char* why = "gone") {
        for (int n = int(seconds * 60 + 0.5); n > 0; --n) { t += 1 / 60.0; if (const std::string l = part.step(t, s, why); !l.empty()) said.push_back(l); }
    }
};

int main() {
    {   // working, gone for 9 s, back: both ends said, with the length and the reason it began with
        Play p;
        p.run(5, Dropout::kThere); p.run(9, Dropout::kMissing, "disagrees"); p.run(1, Dropout::kThere);
        EXPECT(p.said.size() == 2 && p.said[0] == "fallback: the camera - disagrees", "%zu lines, %s", p.said.size(), p.said.empty() ? "" : p.said[0].c_str());
        EXPECT(p.said.size() == 2 && p.said[1] == "fallback over: the camera - disagrees, lasted 9.0 s, back", "%s", p.said.size() < 2 ? "" : p.said[1].c_str());
        p.run(0.3, Dropout::kMissing); p.run(1, Dropout::kThere);
        EXPECT(p.said.size() == 2, "a third of a second is not worth a line");
    }
    {   // never there: 15 s of play first, however many menus lie between - what GAMMA's inventory was, and nothing said it
        Play p;
        for (int i = 0; i < 2; ++i) { p.run(7, Dropout::kMissing, "effects"); p.run(20, Dropout::kNotAsked); }
        EXPECT(p.said.empty(), "still being proven: %zu lines", p.said.size());
        p.run(3, Dropout::kMissing, "effects");
        EXPECT(p.said.size() == 1 && p.said[0] == "fallback: the camera - not once so far: effects", "%zu lines", p.said.size());
    }
    {   // a menu ends it, and so does a loading screen without frames: its own length is not counted
        Play p;
        p.run(1, Dropout::kThere); p.run(2, Dropout::kMissing); p.run(1, Dropout::kNotAsked);
        EXPECT(p.said.size() == 2 && std::strstr(p.said[1].c_str(), "lasted 2.0 s, not asked"), "a menu");
        p.said.clear();
        p.run(2, Dropout::kMissing); p.t += 30; p.run(0.2, Dropout::kMissing); p.run(1, Dropout::kThere);
        EXPECT(p.said.size() == 2 && std::strstr(p.said[1].c_str(), "lasted 2.0 s, no frames"), "a loading screen: %s", p.said.size() < 2 ? "" : p.said[1].c_str());
    }
    if (!failures) std::printf("dropout tests passed\n");
    return failures ? 1 : 0;
}
