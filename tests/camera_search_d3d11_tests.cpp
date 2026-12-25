// The camera search's Direct3D 11 side (src/addon/camera_search.cpp, E029): the add-on's own code, compiled here whole, driven through
// its ReShade callbacks by a scripted game on a fake device. Every frame's matrices sent to the presenter (take) are hashed in order:
// the hash is pinned to what E028 8301d4b's code gives for the same script, so a change to how the hooks keep their books must leave
// what is found, in what order, exactly as it was. The script covers what the Direct3D 11 path decides on: maps and unmaps (whole
// buffers), update_buffer (whole and partial, at an offset), a buffer refilled in place with no bind between (read at the write), buffers
// that are not constant buffers and maps for reading (ignored), a buffer destroyed and made again under the same handle (as a constant
// buffer of another size, as a vertex buffer, as a constant buffer again), pause and resume with a map in flight across each, and the
// presenter's side: no places held, places held and predicting, held and not predicting (searched every frame), not yet judged (two
// frames of eight), other places held (their slots found again), none, and the first ones again - with more constants a frame than the
// search's budget, so the window moves.
//
// --bench: the Direct3D 11 write path's cost (map and unmap of a constant buffer, Anomaly's mix: E028 measured ~4700 unmaps and
// ~3.3 MB kept a frame), timed through the same callbacks, with the caches warm and with 1 MB touched between writes as a game's draw
// work would. A CPU microbenchmark: run it on the build before and after a change, on the same machine.
#include "addon/camera_search.cpp"

#include <cinttypes>

static int failures = 0;
#define EXPECT(cond, msg) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); } } while (0)

namespace {
using namespace reshade::api;
namespace cs = fw::camera_search;
using fw::MatrixCandidate;
using fw::kMatrixCandidates;

// A device that knows the buffers the script made, and nothing more.
struct FakeDevice final : device {
    std::unordered_map<std::uint64_t, resource_desc> descs;  // (one lookup: about what Direct3D 11's GetType and GetDesc cost ReShade)
    std::uint64_t unmapped = 0;
    uint64_t get_native() const override { return 0; }
    void get_private_data(const uint8_t[16], uint64_t* data) const override { if (data) *data = 0; }
    void set_private_data(const uint8_t[16], const uint64_t) override {}
    device_api api = device_api::d3d11;
    std::unordered_map<std::uint64_t, void*> memory;  // (Direct3D 12: what each upload buffer maps to)
    device_api get_api() const override { return api; }
    bool check_capability(device_caps) const override { return false; }
    bool check_format_support(format, resource_usage) const override { return false; }
    bool create_sampler(const sampler_desc&, sampler*) override { return false; }
    void destroy_sampler(sampler) override {}
    bool create_resource(const resource_desc&, const subresource_data*, resource_usage, resource*, void**) override { return false; }
    void destroy_resource(resource) override {}
    resource_desc get_resource_desc(resource r) const override {
        const auto it = descs.find(r.handle);
        return it == descs.end() ? resource_desc{} : it->second;
    }
    bool create_resource_view(resource, resource_usage, const resource_view_desc&, resource_view*) override { return false; }
    void destroy_resource_view(resource_view) override {}
    resource get_resource_from_view(resource_view) const override { return {0}; }
    resource_view_desc get_resource_view_desc(resource_view) const override { return {}; }
    bool map_buffer_region(resource r, uint64_t, uint64_t, map_access, void** data) override {
        const auto it = memory.find(r.handle);
        if (it == memory.end()) return false;
        *data = it->second;
        return true;
    }
    void unmap_buffer_region(resource) override { ++unmapped; }
    bool map_texture_region(resource, uint32_t, const subresource_box*, map_access, subresource_data*) override { return false; }
    void unmap_texture_region(resource, uint32_t) override {}
    void update_buffer_region(const void*, resource, uint64_t, uint64_t) override {}
    void update_texture_region(const subresource_data&, resource, uint32_t, const subresource_box*) override {}
    bool create_pipeline(pipeline_layout, uint32_t, const pipeline_subobject*, pipeline*) override { return false; }
    void destroy_pipeline(pipeline) override {}
    bool create_pipeline_layout(uint32_t, const pipeline_layout_param*, pipeline_layout*) override { return false; }
    void destroy_pipeline_layout(pipeline_layout) override {}
    bool allocate_descriptor_tables(uint32_t, pipeline_layout, uint32_t, descriptor_table*) override { return false; }
    void free_descriptor_tables(uint32_t, const descriptor_table*) override {}
    void get_descriptor_heap_offset(descriptor_table, uint32_t, uint32_t, descriptor_heap* heap, uint32_t* offset) const override { if (heap) *heap = {api == device_api::d3d12 ? 0x10ull : 0ull}; if (offset) *offset = 0; }
    void copy_descriptor_tables(uint32_t, const descriptor_table_copy*) override {}
    void update_descriptor_tables(uint32_t, const descriptor_table_update*) override {}
    bool create_query_heap(query_type, uint32_t, query_heap*) override { return false; }
    void destroy_query_heap(query_heap) override {}
    bool get_query_heap_results(query_heap, query_type, uint32_t, uint32_t, void*, uint32_t) override { return false; }
    void set_resource_name(resource, const char*) override {}
    void set_resource_view_name(resource_view, const char*) override {}
    bool create_fence(uint64_t, fence_flags, fence*, void**) override { return false; }
    void destroy_fence(fence) override {}
    uint64_t get_completed_fence_value(fence) const override { return 0; }
    bool wait(fence, uint64_t, uint64_t) override { return false; }
    bool signal(fence, uint64_t) override { return false; }
    bool get_property(device_properties, void*) const override { return false; }
    uint64_t get_resource_view_gpu_address(resource_view) const override { return 0; }
    void get_acceleration_structure_size(acceleration_structure_type, acceleration_structure_build_flags, uint32_t, const acceleration_structure_build_input*, uint64_t*, uint64_t*, uint64_t*) const override {}
    bool get_pipeline_shader_group_handles(pipeline, uint32_t, uint32_t, void*) override { return false; }
};

// The immediate context: only its device is asked for.
struct FakeContext final : command_list {
    device* dev = nullptr;
    uint64_t get_native() const override { return 0; }
    void get_private_data(const uint8_t[16], uint64_t* data) const override { if (data) *data = 0; }
    void set_private_data(const uint8_t[16], const uint64_t) override {}
    device* get_device() override { return dev; }
    void barrier(uint32_t, const resource*, const resource_usage*, const resource_usage*) override {}
    void begin_render_pass2(uint32_t, const render_pass_render_target_desc*, const render_pass_depth_stencil_desc*, render_pass_flags) override {}
    void end_render_pass() override {}
    void bind_render_targets_and_depth_stencil(uint32_t, const resource_view*, resource_view) override {}
    void bind_pipeline(pipeline_stage, pipeline) override {}
    void bind_pipeline_states(uint32_t, const dynamic_state*, const uint32_t*) override {}
    void bind_viewports(uint32_t, uint32_t, const viewport*) override {}
    void bind_scissor_rects(uint32_t, uint32_t, const rect*) override {}
    void push_constants(shader_stage, pipeline_layout, uint32_t, uint32_t, uint32_t, const void*) override {}
    void push_descriptors(shader_stage, pipeline_layout, uint32_t, const descriptor_table_update&) override {}
    void bind_descriptor_tables2(shader_stage, pipeline_layout, uint32_t, uint32_t, const descriptor_table*, uint32_t, const uint32_t*) override {}
    void bind_index_buffer(resource, uint64_t, uint32_t) override {}
    void bind_vertex_buffers(uint32_t, uint32_t, const resource*, const uint64_t*, const uint32_t*) override {}
    void bind_stream_output_buffers(uint32_t, uint32_t, const resource*, const uint64_t*, const uint64_t*, const resource*, const uint64_t*) override {}
    void draw(uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void draw_indexed(uint32_t, uint32_t, uint32_t, int32_t, uint32_t) override {}
    void dispatch(uint32_t, uint32_t, uint32_t) override {}
    void draw_or_dispatch_indirect(indirect_command, resource, uint64_t, uint32_t, uint32_t) override {}
    void copy_resource(resource, resource) override {}
    void copy_buffer_region(resource, uint64_t, resource, uint64_t, uint64_t) override {}
    void copy_buffer_to_texture(resource, uint64_t, uint32_t, uint32_t, resource, uint32_t, const subresource_box*) override {}
    void copy_texture_region(resource, uint32_t, const subresource_box*, resource, uint32_t, const subresource_box*, filter_mode) override {}
    void copy_texture_to_buffer(resource, uint32_t, const subresource_box*, resource, uint64_t, uint32_t, uint32_t) override {}
    void resolve_texture_region(resource, uint32_t, const subresource_box*, resource, uint32_t, uint32_t, uint32_t, uint32_t, format) override {}
    void clear_depth_stencil_view(resource_view, const float*, const uint8_t*, uint32_t, const rect*) override {}
    void clear_render_target_view(resource_view, const float[4], uint32_t, const rect*) override {}
    void clear_unordered_access_view_uint(resource_view, const uint32_t[4], uint32_t, const rect*) override {}
    void clear_unordered_access_view_float(resource_view, const float[4], uint32_t, const rect*) override {}
    void generate_mipmaps(resource_view) override {}
    void begin_query(query_heap, query_type, uint32_t) override {}
    void end_query(query_heap, query_type, uint32_t) override {}
    void copy_query_heap_results(query_heap, query_type, uint32_t, uint32_t, resource, uint64_t, uint32_t) override {}
    void begin_debug_event(const char*, const float[4]) override {}
    void end_debug_event() override {}
    void insert_debug_marker(const char*, const float[4]) override {}
    void dispatch_mesh(uint32_t, uint32_t, uint32_t) override {}
    void dispatch_rays(resource, uint64_t, uint64_t, resource, uint64_t, uint64_t, uint64_t, resource, uint64_t, uint64_t, uint64_t, resource, uint64_t, uint64_t, uint64_t, uint32_t, uint32_t, uint32_t) override {}
    void copy_acceleration_structure(resource_view, resource_view, acceleration_structure_copy_mode) override {}
    void build_acceleration_structure(acceleration_structure_type, acceleration_structure_build_flags, uint32_t, const acceleration_structure_build_input*, resource, uint64_t, resource_view, resource_view, acceleration_structure_build_mode) override {}
    void query_acceleration_structures(uint32_t, const resource_view*, query_heap, query_type, uint32_t) override {}
    void update_buffer_region(const void*, resource, uint64_t, uint64_t) override {}
    void update_texture_region(const subresource_data&, resource, uint32_t, const subresource_box*) override {}
};

FakeDevice g_device;
FakeContext g_context;
const pipeline_layout kLayout{0x5eed0001};

resource_desc constant_buffer(std::uint64_t size) {
    resource_desc d{};
    d.type = resource_type::buffer;
    d.buffer.size = size;
    d.heap = memory_heap::upload;
    d.usage = resource_usage::constant_buffer;
    return d;
}
resource_desc vertex_buffer(std::uint64_t size) {
    resource_desc d = constant_buffer(size);
    d.usage = resource_usage::vertex_buffer;
    return d;
}

// The game's memory for a map: the driver's, written by the game between its Map and Unmap.
struct GameBuffer { std::uint64_t handle = 0, size = 0; std::vector<float> memory; };

// The camera this frame: world to clip, its last row the forward (length 1) - and the frame before's, as a game keeps it for motion.
void camera(int frame, float* m) {
    const float yaw = 0.013f * float(frame) + 0.002f * float(frame % 7), pitch = 0.004f * float(frame % 11);
    const float fx = std::sin(yaw) * std::cos(pitch), fy = std::sin(pitch), fz = std::cos(yaw) * std::cos(pitch);
    const float r[16] = {1.2f * std::cos(yaw), 0.0f, -1.2f * std::sin(yaw), 0.3f + 0.01f * float(frame),
                         -0.1f * fy, 1.7f, 0.05f, -1.1f,
                         fx * 1.0001f, fy * 1.0001f, fz * 1.0001f, -0.1f,
                         fx, fy, fz, 5.0f + 0.02f * float(frame)};
    std::memcpy(m, r, sizeof(r));
}
// What fills the rest: values no camera has, different each write (a game's lights, colours, times).
void fill(float* to, std::size_t count, std::uint32_t seed) {
    std::uint32_t s = seed * 2654435761u + 12345u;
    for (std::size_t i = 0; i < count; ++i) { s = s * 1664525u + 1013904223u; to[i] = float(int(s >> 20) % 4000 - 2000) * 0.37f; }
}
// An object's world matrix (3x4 rows, its move in the last column): of the shape the search passes over.
void object(int frame, int n, float* m) {
    const float a = 0.1f * float(n) + 0.03f * float(frame);
    const float r[16] = {std::cos(a), 0, std::sin(a), 10.0f * float(n), 0, 1, 0, 2.0f, -std::sin(a), 0, std::cos(a), -3.0f * float(n), 0, 0, 0, 1};
    std::memcpy(m, r, sizeof(r));
}

struct Script {
    std::vector<GameBuffer> shaders;   // ($Globals of each shader: bound to b0-b3 of the vertex and pixel stages, draw after draw)
    GameBuffer refill;                 // (bound once, refilled in place: read at its writes)
    GameBuffer partial;                // (updated at an offset, whole now and then)
    GameBuffer vertices;               // (a dynamic vertex buffer: not a constant buffer)
    std::uint64_t written = 0;         // (constant buffer writes, for the bench)
};
Script g_script;

void make(GameBuffer& b, std::uint64_t handle, std::uint64_t size, bool constants = true) {
    b.handle = handle;
    b.size = size;
    b.memory.assign(size / 4, 0.0f);
    g_device.descs[handle] = constants ? constant_buffer(size) : vertex_buffer(size);
}

// The game's Map(WRITE_DISCARD), its writes and Unmap: the add-on sees the pointer at the map and copies at the unmap.
void map_write_unmap(GameBuffer& b, int frame, int draw, int camera_at) {
    void* data = b.memory.data();
    cs::on_map(&g_device, resource{b.handle}, 0, UINT64_MAX, map_access::write_discard, &data);
    fill(b.memory.data(), b.memory.size(), std::uint32_t(frame * 1000 + draw));
    if (camera_at >= 0 && std::uint64_t(camera_at) + 64 <= b.size) camera(frame, b.memory.data() + camera_at / 4);
    if (camera_at >= 0 && std::uint64_t(camera_at) + 128 <= b.size) camera(frame - 1, b.memory.data() + camera_at / 4 + 16);
    if (b.size >= 512) object(frame, draw, b.memory.data() + 64);
    cs::on_unmap(&g_device, resource{b.handle});
    ++g_script.written;
}
void bind(shader_stage stage, std::uint32_t binding, std::initializer_list<buffer_range> ranges) {
    std::vector<buffer_range> list(ranges);
    descriptor_table_update u{};
    u.binding = binding;
    u.count = std::uint32_t(list.size());
    u.type = descriptor_type::constant_buffer;
    u.descriptors = list.data();
    cs::on_push_descriptors(&g_context, stage, kLayout, 0, u);
}
void bind_samplers() {  // (most of what Anomaly pushes: returned from at once)
    std::uint64_t samplers[4] = {0x700, 0x701, 0x702, 0x703};
    descriptor_table_update u{};
    u.count = 4;
    u.type = descriptor_type::sampler;
    u.descriptors = samplers;
    cs::on_push_descriptors(&g_context, shader_stage::pixel, kLayout, 3, u);
}

// One frame of the scripted game. events: what happens to the resources this frame (lifecycle, pause).
void play_frame(int frame, bool lifecycle) {
    Script& s = g_script;
    // (frame 30: a held buffer destroyed and made again under its handle, smaller; 45: made again as a vertex buffer; 52: a constant buffer again)
    if (lifecycle && frame == 30) { cs::on_destroy(&g_device, resource{s.shaders[0].handle}); make(s.shaders[0], s.shaders[0].handle, 768); }
    if (lifecycle && frame == 45) { cs::on_destroy(&g_device, resource{s.shaders[3].handle}); make(s.shaders[3], s.shaders[3].handle, 2048, false); }
    if (lifecycle && frame == 52) { cs::on_destroy(&g_device, resource{s.shaders[3].handle}); make(s.shaders[3], s.shaders[3].handle, 1024); }
    // (the refilled buffer: bound once at the start, written twice, bound to nothing between)
    bind(shader_stage::vertex, 7, {{resource{s.refill.handle}, 0, UINT64_MAX}});
    map_write_unmap(s.refill, frame, 900, 128);
    bind_samplers();
    const int draws = 200;
    for (int d = 0; d < draws; ++d) {
        GameBuffer& b = s.shaders[std::size_t(d) % s.shaders.size()];
        const bool constants = g_device.descs[b.handle].usage == resource_usage::constant_buffer;
        // (the camera where each shader keeps it: at 0 in some, at 256 in others, at 1024 in the large ones; none in the rest)
        const int where = (d % 5 == 0) ? 0 : (d % 5 == 1) ? 256 : (d % 5 == 2 && b.size >= 2048) ? 1024 : -1;
        if (lifecycle && frame == 60 && d == 10) {  // (paused with a map in flight: the unmap after resume copies nothing; a map while paused, unmapped after: nothing)
            void* data = b.memory.data();
            cs::on_map(&g_device, resource{b.handle}, 0, UINT64_MAX, map_access::write_discard, &data);
            cs::pause();
            cs::on_map(&g_device, resource{s.shaders[1].handle}, 0, UINT64_MAX, map_access::write_discard, &data);
            fill(b.memory.data(), b.memory.size(), 77);
            cs::resume();
            cs::on_unmap(&g_device, resource{b.handle});
            cs::on_unmap(&g_device, resource{s.shaders[1].handle});
        }
        if (constants) map_write_unmap(b, frame, d, where);
        else {
            void* data = b.memory.data();
            cs::on_map(&g_device, resource{b.handle}, 0, UINT64_MAX, map_access::write_discard, &data);
            cs::on_unmap(&g_device, resource{b.handle});
        }
        // (read back, not written: ignored)
        if (d % 17 == 3) { void* data = b.memory.data(); cs::on_map(&g_device, resource{b.handle}, 0, UINT64_MAX, map_access::read_only, &data); cs::on_unmap(&g_device, resource{b.handle}); }
        // (the dynamic vertices of each draw)
        { void* data = s.vertices.memory.data(); cs::on_map(&g_device, resource{s.vertices.handle}, 0, UINT64_MAX, map_access::write_only, &data); cs::on_unmap(&g_device, resource{s.vertices.handle}); }
        const shader_stage stage = (d & 1) ? shader_stage::pixel : shader_stage::vertex;
        const std::uint32_t binding = std::uint32_t(d % 4);
        if (d % 9 == 4) bind(stage, binding, {{resource{b.handle}, 0, UINT64_MAX}, {resource{s.partial.handle}, 0, UINT64_MAX}});  // (two slots at once)
        else if (d % 13 == 6 && b.size >= 1024) bind(stage, binding, {{resource{b.handle}, 256, 512}});  // (*SetConstantBuffers1: a range)
        else bind(stage, binding, {{resource{b.handle}, 0, UINT64_MAX}});
        if (d == 20) {  // (the partial buffer: its camera updated alone at 256, the whole of it every tenth frame)
            if (frame % 10 == 0) {
                std::vector<float> all(s.partial.size / 4);
                fill(all.data(), all.size(), std::uint32_t(frame));
                camera(frame, all.data() + 64);
                cs::on_update_buffer(&g_device, all.data(), resource{s.partial.handle}, 0, UINT64_MAX);
            } else {
                float m[16];
                camera(frame, m);
                cs::on_update_buffer(&g_device, m, resource{s.partial.handle}, 256, 64);
            }
            ++g_script.written;
        }
        if (d == 40) map_write_unmap(s.refill, frame, 901, 128);  // (written again, no bind since the last)
    }
}

void setup_script() {
    Script& s = g_script;
    s.shaders.resize(48);
    const std::uint64_t sizes[] = {256, 512, 768, 1024, 1536, 2048, 3072, 4096};
    for (std::size_t i = 0; i < s.shaders.size(); ++i) make(s.shaders[i], 0x10000 + i * 0x40, sizes[(i * 5 + i / 8) % 8]);
    make(s.refill, 0x20000, 1024);
    make(s.partial, 0x20040, 1024);
    make(s.vertices, 0x20080, 65536, false);
    cs::g_on = true;
}

std::uint64_t fnv(std::uint64_t h, const void* data, std::size_t size) {
    const auto* b = static_cast<const std::uint8_t*>(data);
    for (std::size_t i = 0; i < size; ++i) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}

// The presenter's part: which places win (the keys whose matrices are this frame's camera), and its verdict.
struct Run { std::uint64_t digest = 14695981039346656037ull; int frames = 0, camera_frames = 0, held_camera_frames = 0, candidates = 0, spent = 0; std::vector<std::uint32_t> winners; };
Run play(bool verbose) {
    Run run;
    static MatrixCandidate out[kMatrixCandidates];
    long held[8] = {};
    long state = 0;
    std::vector<std::uint32_t> winners;  // (in the order first found)
    for (int frame = 0; frame < 120; ++frame) {
        play_frame(frame, true);
        const std::uint32_t n = cs::take(out, kMatrixCandidates, frame >= 12 ? held : nullptr, state);
        float truth[16];
        camera(frame, truth);
        bool found = false;
        std::uint32_t from_held = 0;
        for (std::uint32_t i = 0; i < n; ++i) {
            run.digest = fnv(run.digest, &out[i].key, sizeof(out[i].key));
            run.digest = fnv(run.digest, &out[i].flags, sizeof(out[i].flags));
            run.digest = fnv(run.digest, out[i].m, sizeof(out[i].m));
            if (std::memcmp(out[i].m, truth, sizeof(truth)) == 0) {
                found = true;
                if (std::find(winners.begin(), winners.end(), out[i].key) == winners.end()) winners.push_back(out[i].key);
                if (frame >= 12) for (const long k : held) from_held += k && std::uint32_t(k) == out[i].key;
            }
        }
        run.digest = fnv(run.digest, &n, sizeof(n));
        run.spent += cs::g_reads_last > 0 && cs::g_window > 0;
        run.candidates += int(n);
        ++run.frames;
        run.camera_frames += found;
        run.held_camera_frames += from_held > 0;
        // (the verdict for the next frame: 12-39 the first three places, predicting; 40-49 not predicting; 50-59 not judged yet;
        // 60-79 other places (the first dropped); 80-89 none; 90- the first three again)
        std::fill(held, held + 8, 0);
        const auto hold = [&](std::size_t from, std::size_t count) { for (std::size_t i = 0; i < count && from + i < winners.size(); ++i) held[i] = long(winners[from + i]); };
        if (frame < 40) { hold(0, 3); state = 1; }
        else if (frame < 50) { hold(0, 3); state = 2; }
        else if (frame < 60) { hold(0, 3); state = 0; }
        else if (frame < 80) { hold(1, 3); state = 1; }
        else if (frame < 90) { state = 0; }
        else { hold(0, 3); state = 1; }
        if (verbose) std::printf("frame %3d: %4u matrices, camera %s, from places held %u, winners %zu; searched from read %u of %u\n", frame, n, found ? "found" : "missed", from_held,
                                 winners.size(), cs::g_window, cs::g_reads_last);
    }
    run.winners = winners;
    return run;
}

// What E028 8301d4b's camera_search.cpp sends for the script above (printed by --print). A change that keeps the books another way
// must not change it.
constexpr std::uint64_t kE028Digest = 0x65ce072f77e4f836ull;

// Direct3D 12: an upload buffer destroyed and another made under its handle - Direct3D gives a freed object's address out again. The new
// one's camera must be found as the old one's was, bound directly or through a descriptor table (`table`).
bool camera_found_after(bool table, bool made_again) {
    static MatrixCandidate out[kMatrixCandidates];
    static std::vector<std::vector<float>> memories;  // (each buffer's own: never freed under a mapping)
    const resource buffer{table ? 0x30000ull : 0x30040ull};
    const int frame = made_again ? 7 : 3;
    if (made_again) cs::on_destroy(&g_device, buffer);
    memories.emplace_back(256, 0.0f);
    camera(frame, memories.back().data());
    g_device.descs[buffer.handle] = constant_buffer(1024);
    g_device.memory[buffer.handle] = memories.back().data();
    const buffer_range range{buffer, 0, 1024};
    descriptor_table_update u{};
    u.count = 1;
    u.type = descriptor_type::constant_buffer;
    u.descriptors = &range;
    if (table) {
        u.table = descriptor_table{0x40};
        cs::on_update_tables(&g_device, 1, &u);
        cs::on_bind_tables(&g_context, shader_stage::vertex, kLayout, 0, 1, &u.table, 0, nullptr);
    } else {
        cs::on_push_descriptors(&g_context, shader_stage::vertex, kLayout, 0, u);
    }
    const std::uint32_t n = cs::take(out, kMatrixCandidates, nullptr, 0);
    float truth[16];
    camera(frame, truth);
    return std::any_of(out, out + n, [&](const MatrixCandidate& c) { return std::memcmp(c.m, truth, sizeof(truth)) == 0; });
}
void made_again_cases() {
    static MatrixCandidate out[kMatrixCandidates];
    g_device.api = device_api::d3d12;
    cs::take(out, kMatrixCandidates, nullptr, 0);  // (the script's places let go: every frame searched, from its first read)
    cs::g_window = 0;
    for (const bool table : {false, true}) {
        EXPECT(camera_found_after(table, false), table ? "Direct3D 12: the camera in an upload buffer bound through a table" : "Direct3D 12: the camera in an upload buffer bound directly");
        EXPECT(camera_found_after(table, true), table ? "...and in one made again under the same handle, through a table" : "...and in one made again under the same handle, bound directly");
    }
    g_device.api = device_api::d3d11;
}

// One configuration of the bench: the median over five rounds of 100 frames of 4700 writes, in us a write.
double bench_round(std::vector<GameBuffer>& buffers, const long* held, bool cold) {
    static std::vector<std::uint8_t> evict(1u << 20);
    static MatrixCandidate out[kMatrixCandidates];
    LARGE_INTEGER f; QueryPerformanceFrequency(&f);
    double rounds[5];
    for (double& round : rounds) {
        double hooks = 0;
        std::uint64_t writes = 0;
        for (int frame = 0; frame < 100; ++frame) {
            for (std::size_t d = 0; d < 4700; ++d) {
                GameBuffer& b = buffers[(d * 7) % buffers.size()];
                if (cold) for (std::size_t i = 0; i < evict.size(); i += 64) evict[i] = std::uint8_t(evict[i] + 1);
                fill(b.memory.data(), b.memory.size(), std::uint32_t(d));  // (the game's write: what it wrote is in the cache when it unmaps)
                if (d % 5 == 0 && b.size >= 64) camera(frame, b.memory.data());
                LARGE_INTEGER t0, t1;
                QueryPerformanceCounter(&t0);
                void* data = b.memory.data();
                cs::on_map(&g_device, resource{b.handle}, 0, UINT64_MAX, map_access::write_discard, &data);
                cs::on_unmap(&g_device, resource{b.handle});
                QueryPerformanceCounter(&t1);
                hooks += double(t1.QuadPart - t0.QuadPart);
                ++writes;
                bind((d & 1) ? shader_stage::pixel : shader_stage::vertex, std::uint32_t(d % 4), {{resource{b.handle}, 0, UINT64_MAX}});
            }
            cs::take(out, kMatrixCandidates, held, 1);
        }
        round = hooks * 1e6 / double(f.QuadPart) / double(writes);
    }
    std::sort(rounds, rounds + 5);
    return rounds[2];
}
void bench(const std::vector<std::uint32_t>& winners) {
    // (Anomaly in E028: ~4700 unmaps a frame of ~270 constant buffers, ~3.3 MB kept - ~700 bytes a write - nearly every frame between
    // searches, the places held predicting. Here: 270 buffers of 64 B to 2 KB, ~700 bytes on average, and the same of 64 B alone - the
    // difference is what the bytes cost)
    SetThreadAffinityMask(GetCurrentThread(), 1ull << 2);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    long held[8] = {};
    for (std::size_t i = 0; i < winners.size() && i < 3; ++i) held[i] = long(winners[i]);
    std::vector<GameBuffer> mixed(270), tiny(270);
    const std::uint64_t sizes[] = {64, 128, 256, 256, 512, 512, 768, 1024, 1536, 2048};
    double total = 0;
    for (std::size_t i = 0; i < mixed.size(); ++i) { make(mixed[i], 0x100000 + i * 0x40, sizes[i % 10]); total += double(sizes[i % 10]); }
    for (std::size_t i = 0; i < tiny.size(); ++i) make(tiny[i], 0x200000 + i * 0x40, 64);
    const double average = total / double(mixed.size());
    for (int cold = 0; cold < 2; ++cold) {
        const double a = bench_round(mixed, held, cold != 0), b = bench_round(tiny, held, cold != 0);
        std::printf("bench (%s): map and unmap of a constant buffer, %.0f bytes on average %.3f us a write, 64 bytes %.3f us; the bytes %.3f us a KB\n",
                    cold ? "1 MB touched between writes" : "warm", average, a, b, (a - b) / ((average - 64.0) / 1024.0));
    }
}
}  // namespace

// (the add-on's diagnostics: off here)
int main(int argc, char** argv) {
    bool print = false, run_bench = false, verbose = false;
    for (int i = 1; i < argc; ++i) {
        print = print || std::strcmp(argv[i], "--print") == 0;
        run_bench = run_bench || std::strcmp(argv[i], "--bench") == 0;
        verbose = verbose || std::strcmp(argv[i], "--verbose") == 0;
    }
    g_context.dev = &g_device;
    setup_script();
    const Run run = play(verbose);
    std::printf("script: %d frames, %d matrices sent, the camera among them on %d frames (from places held on %d), the window moved on %d, digest 0x%016" PRIx64 "\n", run.frames,
                run.candidates, run.camera_frames, run.held_camera_frames, run.spent, run.digest);
    if (!print) {
        EXPECT(run.digest == kE028Digest, "the matrices sent, in their order, are E028's for the same script");
        EXPECT(run.camera_frames >= 100, "the camera found on most frames of the script");
        EXPECT(run.held_camera_frames >= 60, "and read from the places held between searches");
        EXPECT(run.spent >= 10, "the budget spent on frames searched: the window moves on");
        EXPECT(g_device.unmapped == 0, "nothing of the game's unmapped by the add-on (Direct3D 11 copies are its own)");
    }
    if (!print) made_again_cases();
    if (run_bench) bench(run.winners);
    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::printf("camera search (Direct3D 11): all passed\n");
    return 0;
}
