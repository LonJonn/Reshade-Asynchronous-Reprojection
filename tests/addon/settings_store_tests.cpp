// The settings remembered per game (E143): what an update keeps, what it puts right, and which settings only the lab reads.
#include "addon/panel/settings_store.hpp"
#include <cstdio>
#include <map>
#include <set>

using namespace fw;

static int failures = 0;
#define EXPECT(cond, what) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, what); } } while (0)

namespace {
std::map<std::string, std::string> g_file;
int g_writes = 0;
const store::Ini kIni{[](const char* key) { const auto i = g_file.find(key); return i == g_file.end() ? std::string() : i->second; },
                      [](const char* key, const char* value) { g_file[key] = value; ++g_writes; }};

Settings defaults() {
    Settings s{};
    s.auto_prediction = 6; s.frame_cap = 1; s.fps_counter = 2; s.fps_counter_scale = 1; s.carry_marks = 1; s.keep_attached = 1; s.follow_share = 1;
    s.hud_from_scene = 2;
    return s;
}
struct Loaded { Settings s = defaults(); store::Store store; };
Loaded load(const char* version, bool lab = false) {
    Loaded l;
    g_writes = 0;
    l.store.load(kIni, l.s, version, lab);
    return l;
}

void choices_survive_an_update() {
    g_file = {{"AutoLatency", "5"}, {"FrameCap", "0"}, {"CarryMovingThings", "1"}, {"FpsCounter", "0"}, {"Gone", "7"}};
    for (const char* version : {"3.0.0+11111111", "3.0.4+22222222", "4.1.0+33333333"}) {
        const Loaded l = load(version);
        EXPECT(l.s.auto_prediction == 5 && l.s.frame_cap == 0 && l.s.carry_objects == 1 && l.s.fps_counter == 0, "what the player chose is kept over an update");
        EXPECT(g_writes == 0 && g_file["Gone"] == "7", "and the file is left alone, keys LARR no longer knows too");
    }
}
void values_that_are_gone_are_put_right() {
    g_file = {{"AutoLatency", "7"}, {"CameraUpdate", "3"}, {"FpsCounterScale", "9"}, {"FrameCap", "nonsense"}, {"HandsByMotion", ""}};
    const Loaded l = load("3.0.3+1");
    EXPECT(l.s.auto_prediction == 6 && g_file["AutoLatency"] == "6", "a saved Neutral is Balanced, in the file too");
    EXPECT(l.s.predict_camera == 0 && g_file["CameraUpdate"] == "0" && l.s.fps_counter_scale == 4, "other values that are not there are put right");
    g_file = {{"InfillWeapon", "3"}, {"InfillEdges", "2"}};
    const Loaded lab = load("3.0.4+1", true);
    EXPECT(lab.s.infill_weapon == 0 && lab.s.infill_edges == 0, "a way of filling that is not there is the new one");
    EXPECT(l.s.frame_cap == 1 && l.s.hands_by_motion == 0, "what cannot be read is the default");
}
void from_before_3_the_defaults() {
    g_file = {{"AutoLatency", "5"}, {"CameraUpdate", "2"}, {"FpsCounterScale", "3"}, {"FollowShare", "4"}};
    for (const char* version : {"2.5.0+1", ""}) {
        const Loaded l = load(version);
        EXPECT(l.s.auto_prediction == 6 && l.s.predict_camera == 2 && l.s.fps_counter_scale == 3, "from before 3.0.0 only what was kept then too");
    }
    const Loaded next = load("3.0.4+1", true);
    EXPECT(next.s.auto_prediction == 6 && next.s.follow_share == 1, "...and the start after does not take the old ones for a choice");
}
void what_no_page_shows_is_the_default() {
    g_file = {{"FollowShare", "0"}, {"MarksWithScenery", "0"}};
    const Loaded l = load("3.0.0+1");
    EXPECT(l.s.follow_share == 1 && l.s.carry_marks == 1 && g_writes == 0, "a value nothing would show is not used");
    const Loaded lab = load("3.0.0+1", true);
    g_file = {{"FollowShare", "0"}, {"MarksWithScenery", "0"}, {"InfillWeapon", "2"}, {"InfillEdges", "1"}};
    const Loaded plain = load("3.0.4+1"), trial = load("3.0.4+1", true);
    EXPECT(plain.s.infill_weapon == 0 && plain.s.infill_edges == 0, "the infill trial counts only in the lab");
    EXPECT(trial.s.infill_weapon == 2 && trial.s.infill_edges == 1, "...and is kept there");
    EXPECT(lab.s.follow_share == 0 && lab.s.carry_marks == 0 && g_writes == 0, "the lab reads it, and it was still there");
}
void changes_are_written_once() {
    g_file.clear();
    Loaded l = load("3.0.4+1");
    l.store.save(kIni, l.s);
    EXPECT(g_file.empty(), "an untouched setting is not written: a better default reaches it later");
    l.s.auto_prediction = 5;
    l.store.save(kIni, l.s);
    l.store.save(kIni, l.s);
    EXPECT(g_writes == 1 && g_file["AutoLatency"] == "5", "a change is written, once");
    l.store.reset(kIni, defaults());
    EXPECT(g_file["AutoLatency"] == "6" && g_file.size() == 1, "reset: the keys that are there, back to the default");
}
void no_row_twice() {
    std::set<std::string> keys;
    for (const auto& r : store::kRows) EXPECT(keys.insert(r.key).second, r.key);
}
}  // namespace

int main() {
    choices_survive_an_update();
    values_that_are_gone_are_put_right();
    from_before_3_the_defaults();
    what_no_page_shows_is_the_default();
    changes_are_written_once();
    no_row_twice();
    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::printf("settings_store tests passed\n");
    return 0;
}
