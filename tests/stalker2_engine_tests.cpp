// The S.T.A.L.K.E.R. 2 adapter's finding of the engine (addon/adapters/unreal5_engine.hpp) on a made-up image, its check of the engine's
// view against Streamline's camera, and the adapter's own capabilities. With the game's exe as argument: the same finding on the real one
// (mapped as an image, read only, nothing run), its results printed.
#include <windows.h>

#include "addon/adapters/stalker2.hpp"
#include "addon/adapters/toolkit/images.hpp"
#include "addon/adapters/unreal5_engine.hpp"
#include <cstdio>

static int failures = 0;
#define EXPECT(cond, what) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, what); } } while (0)

using namespace fw;
using namespace fw::adapters;
using namespace fw::adapters::stalker2;

namespace {

// Code at 0x1000, constants at 0x4000; pointers count from a base other than where it lies.
struct Made {
    static constexpr std::uint32_t kText = 0x1000, kTextSize = 0x3000, kRdata = 0x4000, kRdataSize = 0x6000;
    static constexpr std::uint64_t kBase = 0x140000000;
    std::vector<std::uint8_t> bytes = std::vector<std::uint8_t>(kRdata + kRdataSize + 0x1000, 0);
    std::uint32_t string_at = 0x4800, record_at = 0x6000, bool_at = 0x3000, class_at = 0x2800;
    std::uint32_t functions[kPatternCount] = {0x1100, 0x1200, 0x1400, 0x1500, 0x1700, 0x1800, 0x1a00};
    static constexpr std::uint32_t kTable = 0x4100;

    template <class T> void put(std::uint32_t at, T v) { std::memcpy(&bytes[at], &v, sizeof v); }
    void put_pattern(int i, std::uint32_t at) {
        const Bytes b = parse(kPatterns[i].bytes);
        std::copy(b.value.begin(), b.value.end(), bytes.begin() + at);
    }
    std::uint32_t text(const void* s, std::size_t n) { const auto at = string_at; std::memcpy(&bytes[at], s, n); string_at += static_cast<std::uint32_t>((n + 9) & ~7u); return at; }
    std::uint32_t name(const char* s) { return text(s, std::strlen(s) + 1); }
    std::uint32_t property(std::uint32_t name_at, std::uint8_t kind, std::uint16_t offset, std::uint8_t mask = 0) {
        const auto r = record_at;
        put<std::uint64_t>(r, kBase + name_at);
        bytes[r + 0x18] = kind;
        put<std::uint16_t>(r + 0x30, 1);
        if (kind == detail::kBool) {
            bytes[bool_at] = 0x80; bytes[bool_at + 1] = 0x89; put<std::uint32_t>(bool_at + 2, offset); bytes[bool_at + 6] = mask; bytes[bool_at + 7] = 0xC3;
            put<std::uint64_t>(r + 0x38, kBase + bool_at);
            bool_at += 16;
        } else put<std::uint16_t>(r + 0x32, offset);
        record_at += 0x48;
        return r;
    }
    void lea(std::uint32_t at, std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint32_t to) {
        bytes[at] = a; bytes[at + 1] = b; bytes[at + 2] = c;
        put<std::int32_t>(at + 3, static_cast<std::int32_t>(to) - static_cast<std::int32_t>(at + 7));
    }
    void register_class(std::uint32_t name_at, std::uint32_t global) {
        lea(class_at, 0x48, 0x8D, 0x15, name_at);
        lea(class_at + 7, 0x4C, 0x8D, 0x05, global);
        class_at += 32;
    }
    Made() {
        for (int i = 0; i < kPatternCount; ++i) put_pattern(i, functions[i]);
        put<std::int32_t>(functions[4] + kUpdatesSendAt, static_cast<std::int32_t>(functions[5] - (functions[4] + kUpdatesSendAt + 4)));
        bytes[functions[5] + kSendSceneCallAt] = 0xE8;
        put<std::int32_t>(functions[5] + kSendSceneCallAt + 1, static_cast<std::int32_t>(functions[6] - (functions[5] + kSendSceneCallAt + 5)));
        put<std::int32_t>(functions[0] + 16, static_cast<std::int32_t>(kTable - (functions[0] + 20)));
        put<std::uint64_t>(kTable + kSlotCalcSceneView * 8, kBase + functions[1]);
        put<std::uint64_t>(kTable + kSlotInitOptions * 8, kBase + functions[2]);
        put<std::uint64_t>(kTable + kSlotProjectionData * 8, kBase + functions[3]);
        for (int c = 0; c < detail::kClassCount; ++c)
            for (int twice = 0; twice < 2; ++twice) register_class(c && twice ? class_name[c] : class_name[c] = text(detail::kClasses[c], (std::wcslen(detail::kClasses[c]) + 1) * 2), 0xA000 + c * 8);
        for (int n = 0; n < detail::kNameCount; ++n) {
            if (n == detail::kCache) record_at += detail::kSameClass + 0x100;
            if (n == detail::kViewTarget) continue;
            names[n] = name(detail::kWanted[n].name);
            records[n] = property(names[n], detail::kWanted[n].kind, static_cast<std::uint16_t>(0x100 + n * 8), static_cast<std::uint8_t>(1 << (n % 8)));
        }
        const auto end = record_at;
        record_at = records[detail::kCache] + 0x24 * 8 * 4;  // (ViewTarget: beside its class's CameraCachePrivate)
        while (bytes[record_at + 0x18]) record_at += 0x48;
        names[detail::kViewTarget] = name("ViewTarget");
        records[detail::kViewTarget] = property(names[detail::kViewTarget], detail::kStruct, 0x340);
        record_at = std::max(end, record_at);
        property(names[detail::kPawn], detail::kObject, 0);  // (a function's parameter of the same name)
        record_at += detail::kSameClass + 0x100;
        property(names[detail::kPawn], detail::kObject, 0x888);  // (another class's)
    }
    std::uint32_t class_name[detail::kClassCount]{}, names[detail::kNameCount]{}, records[detail::kNameCount]{};
    Image image() const { return {bytes.data(), kBase, kText, kTextSize, kRdata, kRdataSize}; }
    std::string find(Layout& l) const { return find_engine(image(), l); }
};

void test_finding() {
    Layout l;
    Made good;
    const std::string why = good.find(l);
    EXPECT(why.empty(), why.c_str());
    EXPECT(l.vtable == Made::kTable && l.calc_scene_view == 0x1200 && l.projection_data == 0x1500, "the table and its functions");
    EXPECT(l.player_controller_class == 0xA000 && l.input_settings_class == 0xA020, "the classes' pointers");
    EXPECT(l.pawn == 0x100 + detail::kPawn * 8 && l.camera_manager == 0x100 + detail::kManager * 8, "of several records of one name, its own class's");
    EXPECT(l.mouse_smoothing.offset == 0x100 + detail::kSmoothing * 8 && l.mouse_smoothing.mask == 1 << (detail::kSmoothing % 8), "a bool's byte and mask from its setter");

    { Made m; m.put_pattern(1, 0x2000); EXPECT(!m.find(l).empty(), "a function found twice"); }
    { Made m; m.bytes[m.functions[3] + 60] ^= 1; EXPECT(!m.find(l).empty(), "a function changed"); }
    { Made m; m.put<std::uint64_t>(Made::kTable + kSlotProjectionData * 8, Made::kBase + 0x1200); EXPECT(!m.find(l).empty(), "another function in a slot"); }
    { Made m; m.put<std::int32_t>(m.functions[4] + kUpdatesSendAt, 0x40); EXPECT(!m.find(l).empty(), "the render updates send by another function"); }
    { Made m; m.bytes[m.functions[5] + kSendSceneCallAt] = 0x90; EXPECT(!m.find(l).empty(), "the sending does not reach the scene"); }
    { Made m; m.bytes[m.functions[5] + 112] ^= 0x10; EXPECT(!m.find(l).empty(), "the place in the world kept elsewhere"); }
    { Made m; m.put<std::int32_t>(m.functions[0] + 16, 0x7000000); EXPECT(!m.find(l).empty(), "a table outside the constants"); }
    { Made m; m.register_class(m.class_name[2], 0xB000); EXPECT(!m.find(l).empty(), "two classes of one name"); }
    { Made m; m.bytes[m.names[detail::kFpType]] = 'X'; EXPECT(!m.find(l).empty(), "a property gone"); }
    { Made m; m.property(m.names[detail::kRoot], detail::kObject, 0x40); EXPECT(!m.find(l).empty(), "a property named twice, and no way to tell"); }
    { Made m; m.bytes[0x3000 + 7] = 0x90; EXPECT(!m.find(l).empty(), "a bool's setter of another shape"); }
    EXPECT(!find_engine(Image{}, l).empty(), "no image");
}

EngineView view(std::uint64_t seq, double yaw_degrees, double pitch_degrees = 0) {
    EngineView v;
    v.seq = seq; v.qpc = static_cast<std::int64_t>(seq) * 100;
    const double r[3] = {pitch_degrees, yaw_degrees, 0}, u[3] = {pitch_degrees + 90, yaw_degrees, 0}, s[3] = {0, yaw_degrees + 90, 0};
    forward_of(r, v.forward); forward_of(u, v.up); forward_of(s, v.right);
    v.p00 = 1; v.p11 = 2.4;
    return v;
}
Camera camera(const EngineView& v) {
    Camera c{};
    for (int i = 0; i < 3; ++i) { c.fwd[i] = float(v.forward[i]); c.up[i] = float(v.up[i]); c.right[i] = float(v.right[i]); }
    return c;
}

void test_check() {
    ViewCheck still;
    for (int i = 1; i < 200; ++i) { still.add(view(i, 10)); still.camera(camera(view(i, 10))); }
    EXPECT(still.state() == Health::kProbation && still.agreed() == 0, "a still camera proves nothing");

    ViewCheck behind;  // (Streamline two frames later, as the render thread is)
    ViewCheck::Match m;
    for (int i = 1; i < 60; ++i) { behind.add(view(i, i * 0.5, i * 0.1)); if (i > 2) m = behind.camera(camera(view(i - 2, (i - 2) * 0.5, (i - 2) * 0.1))); }
    EXPECT(behind.state() == Health::kHealthy && behind.disagreed() == 0, "the same views two frames later: trusted");
    EXPECT(m.seq == 57 && m.behind == 2 && m.made == 5700, "and which one it was");

    ViewCheck wrong;
    for (int i = 1; i < 60; ++i) { wrong.add(view(i, i * 0.5)); wrong.camera(camera(view(i, 180 + i * 0.5))); }
    EXPECT(wrong.state() == Health::kDetached && wrong.agreed() == 0, "another camera: let go");
    for (int i = 60; i < 200; ++i) { wrong.add(view(i, i * 0.5)); wrong.camera(camera(view(i, i * 0.5))); }
    EXPECT(wrong.state() == Health::kDetached, "for the run");

    ViewCheck rolled;
    for (int i = 1; i < 60; ++i) {
        EngineView v = view(i, i * 0.5);
        rolled.add(v);
        std::swap(v.up, v.right);
        rolled.camera(camera(v));
    }
    EXPECT(rolled.state() == Health::kDetached, "the same direction, rolled: not the same view");
}

void test_view() {
    std::vector<std::uint8_t> data(kDataSize, 0);
    const EngineView want = view(1, 30, -20);
    const double origin[3] = {123456.5, -98765.25, 300};
    double r[4][4]{}, p[4][4]{};
    for (int i = 0; i < 3; ++i) { r[i][0] = want.right[i]; r[i][1] = want.up[i]; r[i][2] = want.forward[i]; }
    r[3][3] = 1; p[0][0] = 1; p[1][1] = 2.4; p[2][3] = 1; p[3][2] = 1;
    auto fill = [&] { std::memcpy(&data[kDataOrigin], origin, 24); std::memcpy(&data[kDataRotation], r, 128); std::memcpy(&data[kDataProjection], p, 128); };
    fill();
    EngineView v;
    EXPECT(read_view(data.data(), v) && v.origin[1] == origin[1] && v.forward[0] == want.forward[0] && v.up[2] == want.up[2] && v.p11 == 2.4, "read as filled");
    r[0][0] *= 1.01; fill();
    EXPECT(!read_view(data.data(), v), "not a rotation");
    r[0][0] /= 1.01; p[3][3] = 1; p[2][3] = 0; fill();
    EXPECT(!read_view(data.data(), v), "not a perspective");

    std::vector<std::uint8_t> root(0x300, 0);
    Pose pose{{0, 0, 0.7071067811865476, 0.7071067811865476}, {10, 20, 30}, 0, {1, 1, 1}, 0};
    std::memcpy(&root[0x130], pose.t, 24);
    std::memcpy(&root[0x1e0], &pose, sizeof pose);
    EXPECT(find_pose_offset(root.data(), 0x300, 0x130) == 0x1e0, "the root's place in the world");
    std::memcpy(&root[0x240], &pose, sizeof pose);
    EXPECT(find_pose_offset(root.data(), 0x300, 0x130) == 0, "two of them: not told");
    std::memset(&root[0x130], 0, 24);
    EXPECT(find_pose_offset(root.data(), 0x300, 0x130) == 0, "a root at the origin: nothing to go by");
    // (turned a quarter to the right about up: its x axis is the world's y)
    EngineView at = view(1, 0);
    at.origin[0] = 9;
    const Seen s = seen_from(at, pose);
    EXPECT(std::fabs(s.at[0] - 20) < 1e-9 && std::fabs(s.at[1] - 30) < 1e-9 && std::fabs(s.at[2] - 1) < 1e-9, "right, up, forward of the camera");
    EXPECT(std::fabs(s.x[0] - 1) < 1e-9 && std::fabs(s.z[1] - 1) < 1e-9, "its axes");
}

void test_adapter() {
    EXPECT(stalker2_matches(GameInfo{L"D:\\x\\Stalker2-Win64-Shipping.exe"}) && !stalker2_matches(GameInfo{L"D:\\x\\Stalker2.exe"}) &&
           !stalker2_matches(GameInfo{L"AnomalyDX11AVX.exe"}) && !stalker2_matches(GameInfo{L""}), "the game's exe, and no other");
    const auto a = stalker2_create();
    EXPECT(a->capabilities() == (kCapForegroundMouse | kCapInputFeed | kCapFirstPerson | kCapViewTurn), "the mouse, the hands and the view turn; no camera, no HUD");
    PlaneSignal by;
    EXPECT(a->first_person_plane(by) && by.source == PlaneSignal::kTarget && by.depth_too, "the hands by the game's own mark, depth to stand in");
    EXPECT(!needs_draw_events(a->capabilities(), PlaneSignal::kDepth) && !needs_draw_events(a->capabilities(), PlaneSignal::kStencil) &&
           !needs_draw_events(a->capabilities(), PlaneSignal::kTarget), "no plane needs the draw events: a target is followed by its own two (E052)");
    EXPECT(needs_draw_events(kCapHud, PlaneSignal::kDepth) && needs_draw_events(kCapFirstPerson), "nor taken from the HUD, or a first person told by its draws");
}

int real(const wchar_t* path) {
    const HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    const HANDLE map = file != INVALID_HANDLE_VALUE ? CreateFileMappingW(file, nullptr, PAGE_READONLY | SEC_IMAGE_NO_EXECUTE, 0, 0, nullptr) : nullptr;
    const auto* base = map ? static_cast<const std::uint8_t*>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0)) : nullptr;
    if (!base) { std::printf("FAIL the exe could not be mapped (%lu)\n", GetLastError()); return 1; }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    Image m{base, 0};
    const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++s) {
        if (!std::strncmp(reinterpret_cast<const char*>(s->Name), ".text", 8)) { m.text = s->VirtualAddress; m.text_size = s->Misc.VirtualSize; }
        if (!std::strncmp(reinterpret_cast<const char*>(s->Name), ".rdata", 8)) { m.rdata = s->VirtualAddress; m.rdata_size = s->Misc.VirtualSize; }
    }
    LARGE_INTEGER a, b, f;
    QueryPerformanceFrequency(&f);
    Layout l;
    std::string why;
    // (the view is relocated or not: whichever base its pointers count from)
    for (const std::uint64_t pointers : {reinterpret_cast<std::uint64_t>(base), std::uint64_t{nt->OptionalHeader.ImageBase}, std::uint64_t{0x140000000}}) {
        m.pointers = pointers;
        QueryPerformanceCounter(&a);
        why = find_engine(m, l);
        QueryPerformanceCounter(&b);
        if (why.empty()) break;
    }
    if (!why.empty()) { std::printf("FAIL real exe: %s\n", why.c_str()); return 1; }
    std::printf("real exe: found in %.0f ms\n  table %x: CalcSceneView %x, InitOptions %x, GetProjectionData %x\n  classes: controller %x, scene %x, primitive %x, "
                "skeletal %x, input settings %x\n  controller: rotation %x, pawn %x, camera manager %x (cache %x)\n  component: root %x, parent %x, children %x, relative "
                "location %x, first-person type %x, only owner %x/%x\n  to the renderer: updates %x, "
                "send %x, scene %x; view target %x\n  view: first-person fov %x, scale %x, used %x/%x\n  input settings: smoothing %x/%x\n",
                double(b.QuadPart - a.QuadPart) * 1e3 / double(f.QuadPart), l.vtable, l.calc_scene_view, l.init_options, l.projection_data, l.player_controller_class,
                l.scene_class, l.primitive_class, l.skeletal_class, l.input_settings_class, l.control_rotation, l.pawn, l.camera_manager, l.camera_cache, l.root,
                l.attach_parent, l.attach_children, l.relative_location, l.first_person_type, l.only_owner_see.offset, l.only_owner_see.mask,
                l.render_updates, l.send_transform, l.scene_update, l.view_target, l.first_person_fov,
                l.first_person_scale, l.use_first_person.offset, l.use_first_person.mask, l.mouse_smoothing.offset, l.mouse_smoothing.mask);
    return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    test_finding();
    test_check();
    test_view();
    test_adapter();
    if (argc > 1) failures += real(argv[1]);
    if (!failures) std::printf("stalker2_engine_tests: all passed\n");
    return failures ? 1 : 0;
}
