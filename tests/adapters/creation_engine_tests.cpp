// Creation Engine discovery, NiCamera validation, turn math and Fallout 4 adapter checks (addon/adapters/creation/creation_engine.hpp,
// fallout4.hpp, fallout4_build.hpp). With Fallout4.exe as argument: maps the real exe read-only and verifies find_engine on it.
#include <windows.h>

#include "addon/adapters/creation/creation_engine.hpp"
#include "addon/adapters/creation/fallout4_build.hpp"
#include "presenter/camera/camera_update.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

using namespace fw;
using namespace fw::adapters;
using namespace fw::adapters::creation;

namespace {

constexpr const Description& kBuild = kFallout4Build;

// Synthetic PE/RTTI image with .text, .rdata, .data, and an import directory matching kFallout4Build.
struct MadeExe {
    static constexpr std::uint32_t kText = 0x1000, kTextSize = 0x3000;
    static constexpr std::uint32_t kRdata = 0x4000, kRdataSize = 0x3000;
    static constexpr std::uint32_t kData = 0x7000, kDataSize = 0x1000;
    static constexpr std::uint64_t kBase = 0x140000000;

    static constexpr std::uint32_t kTypeDesc = 0x7100;
    static constexpr std::uint32_t kCol = 0x4100;
    static constexpr std::uint32_t kVtableSlot0 = 0x4208;  // kVtableSlot0 - 8 holds &COL
    static constexpr std::uint32_t kDummyFn = 0x1100;
    static constexpr std::uint32_t kUpdateFn = 0x1200;
    static constexpr std::uint32_t kRebuildFn = 0x1500;
    static constexpr std::uint32_t kImportDir = 0x5000;
    static constexpr std::uint32_t kDllName = 0x5100;
    static constexpr std::uint32_t kInt = 0x5200;
    static constexpr std::uint32_t kIat = 0x5300;
    static constexpr std::uint32_t kHintName = 0x5400;

    std::vector<std::uint8_t> bytes = std::vector<std::uint8_t>(kData + kDataSize + 0x1000, 0);

    template <class T> void put(std::uint32_t at, T v) { std::memcpy(&bytes[at], &v, sizeof(v)); }

    void write_pattern(std::uint32_t at, const char* hex) {
        const toolkit::Bytes p = toolkit::parse(hex);
        for (std::size_t i = 0; i < p.value.size(); ++i) bytes[at + i] = p.value[i];
    }

    MadeExe() {
        // TypeDescriptor in .data: 16-byte header + decorated name.
        std::memcpy(&bytes[kTypeDesc + 16], kBuild.camera_rtti, std::strlen(kBuild.camera_rtti) + 1);
        // CompleteObjectLocator in .rdata.
        const std::uint32_t col[6] = {1, 0, 0, kTypeDesc, 0, kCol};
        std::memcpy(&bytes[kCol], col, sizeof(col));
        // Vtable: locator pointer at kVtableSlot0 - 8, then vtable_count pointers into .text.
        put<std::uint64_t>(kVtableSlot0 - 8, kBase + kCol);
        for (int i = 0; i < kBuild.vtable_count; ++i)
            put<std::uint64_t>(kVtableSlot0 + std::uint32_t(i) * 8,
                               kBase + (i == kBuild.slot_update_world_data ? kUpdateFn : kDummyFn));
        // UpdateWorldData thunk with tail-jump to kRebuildFn.
        write_pattern(kUpdateFn, kBuild.update_thunk);
        const std::int32_t rel = static_cast<std::int32_t>(kRebuildFn) -
                                 static_cast<std::int32_t>(kUpdateFn + kBuild.update_jump_at + 4);
        put<std::int32_t>(kUpdateFn + kBuild.update_jump_at, rel);
        // Rebuild code checks.
        for (const ByteCheck& c : kBuild.rebuild_checks)
            if (c.bytes && *c.bytes) write_pattern(kRebuildFn + c.offset, c.bytes);
        // Import directory: USER32.dll -> GetRawInputData at IAT slot 1 (slot 0 is another import).
        IMAGE_IMPORT_DESCRIPTOR desc{};
        desc.OriginalFirstThunk = kInt;
        desc.Name = kDllName;
        desc.FirstThunk = kIat;
        put(kImportDir, desc);
        std::memcpy(&bytes[kDllName], "user32.dll", 11);
        std::memcpy(&bytes[kHintName + 2], "ShowCursor", 11);
        std::memcpy(&bytes[kHintName + 32 + 2], kBuild.raw_input_fn, std::strlen(kBuild.raw_input_fn) + 1);
        put<std::uint64_t>(kInt + 0, kHintName);
        put<std::uint64_t>(kInt + 8, kHintName + 32);
        put<std::uint64_t>(kIat + 0, kBase + 0x9000);
        put<std::uint64_t>(kIat + 8, kBase + 0x9008);
    }

    rtti::Image image() const {
        rtti::Image m;
        m.base = bytes.data();
        m.pointers = kBase;
        m.text = {kText, kTextSize};
        m.rdata = {kRdata, kRdataSize};
        m.data = {kData, kDataSize};
        m.import_rva = kImportDir;
        m.import_size = 0x100;
        return m;
    }

    std::string find(Layout& l) const { return find_engine(image(), kBuild, l); }
};

void test_find_engine() {
    Layout l;
    MadeExe good;
    const std::string why = good.find(l);
    EXPECT(why.empty(), "valid image found: %s", why.c_str());
    EXPECT(l.vtable == MadeExe::kVtableSlot0, "vtable RVA 0x%x", l.vtable);
    EXPECT(l.update_world_data == MadeExe::kUpdateFn, "UpdateWorldData RVA 0x%x", l.update_world_data);
    EXPECT(l.rebuild == MadeExe::kRebuildFn, "rebuild RVA 0x%x", l.rebuild);
    EXPECT(l.raw_input_iat == MadeExe::kIat + 8, "GetRawInputData IAT RVA 0x%x", l.raw_input_iat);

    // Unknown exe / changed build: every check must fail closed and leave Layout zeroed.
    EXPECT(!find_engine(rtti::Image{}, kBuild, l).empty() && l.vtable == 0, "empty image refused");
    {
        MadeExe m;
        m.bytes[MadeExe::kTypeDesc + 16] = 'X';
        EXPECT(!m.find(l).empty() && l.vtable == 0, "missing NiCamera RTTI refused");
    }
    {
        MadeExe m;
        m.put<std::uint64_t>(MadeExe::kVtableSlot0 + std::uint32_t(kBuild.vtable_count - 1) * 8, 0);
        EXPECT(!m.find(l).empty() && l.vtable == 0, "shorter vtable (another version) refused");
    }
    {
        MadeExe m;
        m.put<std::uint64_t>(MadeExe::kVtableSlot0 + std::uint32_t(kBuild.vtable_count) * 8, MadeExe::kBase + MadeExe::kDummyFn);
        EXPECT(!m.find(l).empty() && l.vtable == 0, "longer vtable (another version) refused");
    }
    {
        MadeExe m;
        m.bytes[MadeExe::kUpdateFn + 5] ^= 0xFF;
        EXPECT(!m.find(l).empty() && l.vtable == 0, "changed UpdateWorldData thunk refused");
    }
    {
        MadeExe m;
        m.put<std::int32_t>(MadeExe::kUpdateFn + kBuild.update_jump_at, 0x200000);
        EXPECT(!m.find(l).empty() && l.vtable == 0, "rebuild outside .text refused");
    }
    {
        MadeExe m;
        m.bytes[MadeExe::kRebuildFn + 0x0e] = 0xB0;  // shifted translate offset
        EXPECT(!m.find(l).empty() && l.vtable == 0, "shifted translate offset in rebuild refused");
    }
    {
        MadeExe m;
        m.bytes[MadeExe::kHintName + 32 + 2] = 'X';
        EXPECT(!m.find(l).empty() && l.vtable == 0, "missing GetRawInputData import refused");
    }
}

void fill_camera(std::vector<std::uint8_t>& buf, double yaw_right, double pitch_up) {
    buf.assign(0x200, 0);
    // Base camera looking along +x, up +z, right = fwd x up = (0, -1, 0).
    const float base[12] = {1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0, 0};
    float rot[12];
    turn_rotate(base, rot, yaw_right, pitch_up);
    std::memcpy(&buf[kBuild.rotate_offset], rot, sizeof(rot));
    const float pos[3] = {100.0f, -200.0f, 64.0f};
    std::memcpy(&buf[kBuild.translate_offset], pos, sizeof(pos));
    const float frustum[6] = {-1.127f, 1.127f, 0.471f, -0.471f, 15.0f, 353840.0f};
    std::memcpy(&buf[kBuild.frustum_offset], frustum, sizeof(frustum));
}

void test_camera_and_math() {
    std::vector<std::uint8_t> cam;
    fill_camera(cam, 0.35, -0.20);
    CameraData d;
    EXPECT(read_camera(cam.data(), kBuild, d), "valid NiCamera read");
    EXPECT(std::fabs(wrap_radians(yaw_right_of(d.rotate) - 0.35)) < 1e-5, "yaw_right recovered (%.6f)", yaw_right_of(d.rotate));
    EXPECT(std::fabs(pitch_of(d.rotate) - (-0.20)) < 1e-5, "pitch recovered (%.6f)", pitch_of(d.rotate));
    EXPECT(std::fabs(d.fov_h - 2.0f * std::atan(1.127f)) < 1e-5f, "horizontal FOV");

    // Turning right (+0.15) moves forward toward +right and increases yaw_right_of by +0.15.
    float turned[12];
    turn_rotate(d.rotate, turned, 0.15, 0.08);
    EXPECT(valid_rotate(turned), "turned rotate remains orthonormal right-handed");
    EXPECT(std::fabs(wrap_radians(yaw_right_of(turned) - 0.50)) < 1e-5, "positive yaw turns right");
    EXPECT(std::fabs(pitch_of(turned) - (-0.12)) < 1e-5, "positive pitch turns up");
    const double along_r = double(turned[0] - d.rotate[0]) * d.rotate[8] + double(turned[1] - d.rotate[1]) * d.rotate[9] +
                           double(turned[2] - d.rotate[2]) * d.rotate[10];
    EXPECT(along_r > 0.14, "forward moved along +right (%.4f)", along_r);

    // Presenter's game_basis (LH observed camera: right = up x fwd) must recover unturned game direction.
    CameraUpdate u{};
    u.active = kCameraPredict;
    u.game = axes_of(d.rotate);
    u.render = axes_of(turned);
    // Observed LH camera at the rendered heading (yaw_right = 0.50, pitch = -0.12, LH with +z up):
    const CameraBasis obs = apply_rotation(
        CameraBasis{{0, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 0, 0}}, {0, 0, 1}, 0.50, -0.12, {0, 0, 0});
    const CameraBasis recovered = game_basis(obs, u);
    const CameraBasis expected_game = apply_rotation(
        CameraBasis{{0, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 0, 0}}, {0, 0, 1}, 0.35, -0.20, {0, 0, 0});
    EXPECT(std::fabs(dot(recovered.fwd, expected_game.fwd) - 1.0) < 1e-5, "game_basis recovers unturned forward");
    EXPECT(std::fabs(yaw_between(recovered.fwd, obs.fwd, {0, 0, 1}) - 0.15) < 1e-4, "presenter yaw_between matches +yaw_right");
    EXPECT(std::fabs(elevation(obs.fwd, {0, 0, 1}) - elevation(recovered.fwd, {0, 0, 1}) - 0.08) < 1e-4, "presenter elevation matches +pitch_up");

    // The camera as the direct camera takes it: a turn right and up and a walk ahead between two frames, seen as such; the sprint's wider view.
    {
        namespace dc = fw::direct_camera;
        CameraData a, b;
        EXPECT(read_camera(cam.data(), kBuild, a), "read");
        b = a;
        turn_rotate(a.rotate, b.rotate, 0.05, 0.02);
        for (int i = 0; i < 3; ++i) b.translate[i] += 7.5f * a.rotate[i];  // (half a near plane ahead)
        b.frustum[0] *= 1.2f; b.frustum[1] *= 1.2f; b.frustum[2] *= 1.2f; b.frustum[3] *= 1.2f;
        const dc::Capture ca = capture_of(a, a.rotate), cb = capture_of(b, b.rotate);
        EXPECT(ca.reason == dc::kOk && cb.reason == dc::kOk && !cb.turned, "both hold (%s, %s)", dc::reason_text(ca.reason), dc::reason_text(cb.reason));
        dc::Source source;
        MatrixCandidate block[dc::kEntries];
        source.begin(ca); source.take(block, dc::kEntries, true, 0, false);
        source.begin(cb);
        EXPECT(source.take(block, dc::kEntries, true, 0, false).count == dc::kEntries, "sent");
        dc::Frame f;
        dc::Motion m;
        EXPECT(dc::decode(block, dc::kEntries, f) && dc::motion(f, m) == dc::kOk, "a motion of it");
        EXPECT(std::fabs(m.turn[0][2] - std::sin(0.05) * std::cos(0.20)) < 2e-3 && std::fabs(m.turn[1][2] - 0.02) < 2e-3, "right and up (%.4f, %.4f)", m.turn[0][2], m.turn[1][2]);
        EXPECT(std::fabs(m.move[2] - 0.5) < 1e-3 && std::fabs(m.move[0]) < 1e-3 && std::fabs(m.move[1]) < 1e-3, "ahead (%.4f %.4f %.4f)", m.move[0], m.move[1], m.move[2]);
        EXPECT(std::fabs(m.prev_fov - 2 * std::atan(0.471)) < 1e-4 && std::fabs(m.fov - 2 * std::atan(0.471 * 1.2)) < 1e-4 && !m.now.standard, "the fields of view, near = 1");
        const dc::Capture ct = capture_of(a, b.rotate);
        EXPECT(ct.turned && std::memcmp(&ct.game_view, &ca.view, sizeof ca.view) == 0, "a turned view, the game's own beside it");
    }

    // Corrupted runtime camera data must be rejected.
    {
        std::vector<std::uint8_t> bad = cam;
        float* r = reinterpret_cast<float*>(&bad[kBuild.rotate_offset]);
        r[0] *= 1.5f;  // non-unit
        EXPECT(!read_camera(bad.data(), kBuild, d), "non-unit rotate rejected");
    }
    {
        std::vector<std::uint8_t> bad = cam;
        float* r = reinterpret_cast<float*>(&bad[kBuild.rotate_offset]);
        r[8] = -r[8]; r[9] = -r[9]; r[10] = -r[10];  // flipped handedness
        EXPECT(!read_camera(bad.data(), kBuild, d), "left-handed rotate rejected");
    }
    {
        std::vector<std::uint8_t> bad = cam;
        float* r = reinterpret_cast<float*>(&bad[kBuild.rotate_offset]);
        r[2] = std::nanf("");
        EXPECT(!read_camera(bad.data(), kBuild, d), "NaN rotate rejected");
    }
    {
        std::vector<std::uint8_t> bad = cam;
        float* f = reinterpret_cast<float*>(&bad[kBuild.frustum_offset]);
        f[4] = 0.0f;
        EXPECT(!read_camera(bad.data(), kBuild, d), "zero near plane rejected");
    }
    {
        std::vector<std::uint8_t> bad = cam;
        float* f = reinterpret_cast<float*>(&bad[kBuild.frustum_offset]);
        f[5] = f[4];
        EXPECT(!read_camera(bad.data(), kBuild, d), "far <= near rejected");
    }
}

int test_real_exe(const wchar_t* path) {
    const HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    const HANDLE map = file != INVALID_HANDLE_VALUE ? CreateFileMappingW(file, nullptr, PAGE_READONLY | SEC_IMAGE_NO_EXECUTE, 0, 0, nullptr) : nullptr;
    const auto* base = map ? static_cast<const std::uint8_t*>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0)) : nullptr;
    if (!base) {
        std::printf("FAIL could not map real exe (%lu)\n", GetLastError());
        if (map) CloseHandle(map);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        return 1;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    LARGE_INTEGER a{}, b{}, f{};
    QueryPerformanceFrequency(&f);
    Layout l;
    std::string why;
    for (const std::uint64_t ptrs : {reinterpret_cast<std::uint64_t>(base), std::uint64_t{nt->OptionalHeader.ImageBase}}) {
        QueryPerformanceCounter(&a);
        why = find_engine(rtti::image_of(base, ptrs), kBuild, l);
        QueryPerformanceCounter(&b);
        if (why.empty()) break;
    }
    UnmapViewOfFile(base);
    CloseHandle(map);
    CloseHandle(file);
    if (!why.empty()) {
        std::printf("FAIL real exe: %s\n", why.c_str());
        return 1;
    }
    std::printf("real Fallout4.exe: verified in %.1f ms (vtable +0x%x, UpdateWorldData +0x%x, rebuild +0x%x, GetRawInputData IAT +0x%x)\n",
                double(b.QuadPart - a.QuadPart) * 1e3 / double(f.QuadPart), l.vtable, l.update_world_data, l.rebuild, l.raw_input_iat);
    return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    test_find_engine();
    test_camera_and_math();
    if (argc > 1) failures += test_real_exe(argv[1]);
    if (!failures) std::printf("creation_engine_tests: all passed\n");
    return failures ? 1 : 0;
}
