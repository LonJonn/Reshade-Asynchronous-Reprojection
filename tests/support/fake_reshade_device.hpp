#pragma once
// No-op reshade::api::device and command_list stubs shared by add-on unit tests that only override a few methods.
#include <reshade.hpp>

namespace fw_test {

struct FakeReShadeDevice : reshade::api::device {
    using api = reshade::api::device_api;
    uint64_t get_native() const override { return 0; }
    void get_private_data(const uint8_t[16], uint64_t* data) const override { if (data) *data = 0; }
    void set_private_data(const uint8_t[16], const uint64_t) override {}
    api get_api() const override { return api::d3d11; }
    bool check_capability(reshade::api::device_caps) const override { return false; }
    bool check_format_support(reshade::api::format, reshade::api::resource_usage) const override { return false; }
    bool create_sampler(const reshade::api::sampler_desc&, reshade::api::sampler*) override { return false; }
    void destroy_sampler(reshade::api::sampler) override {}
    bool create_resource(const reshade::api::resource_desc&, const reshade::api::subresource_data*, reshade::api::resource_usage, reshade::api::resource*, void**) override { return false; }
    void destroy_resource(reshade::api::resource) override {}
    reshade::api::resource_desc get_resource_desc(reshade::api::resource) const override { return {}; }
    bool create_resource_view(reshade::api::resource, reshade::api::resource_usage, const reshade::api::resource_view_desc&, reshade::api::resource_view*) override { return false; }
    void destroy_resource_view(reshade::api::resource_view) override {}
    reshade::api::resource get_resource_from_view(reshade::api::resource_view) const override { return {0}; }
    reshade::api::resource_view_desc get_resource_view_desc(reshade::api::resource_view) const override { return {}; }
    bool map_buffer_region(reshade::api::resource, uint64_t, uint64_t, reshade::api::map_access, void**) override { return false; }
    void unmap_buffer_region(reshade::api::resource) override {}
    bool map_texture_region(reshade::api::resource, uint32_t, const reshade::api::subresource_box*, reshade::api::map_access, reshade::api::subresource_data*) override { return false; }
    void unmap_texture_region(reshade::api::resource, uint32_t) override {}
    void update_buffer_region(const void*, reshade::api::resource, uint64_t, uint64_t) override {}
    void update_texture_region(const reshade::api::subresource_data&, reshade::api::resource, uint32_t, const reshade::api::subresource_box*) override {}
    bool create_pipeline(reshade::api::pipeline_layout, uint32_t, const reshade::api::pipeline_subobject*, reshade::api::pipeline*) override { return false; }
    void destroy_pipeline(reshade::api::pipeline) override {}
    bool create_pipeline_layout(uint32_t, const reshade::api::pipeline_layout_param*, reshade::api::pipeline_layout*) override { return false; }
    void destroy_pipeline_layout(reshade::api::pipeline_layout) override {}
    bool allocate_descriptor_tables(uint32_t, reshade::api::pipeline_layout, uint32_t, reshade::api::descriptor_table*) override { return false; }
    void free_descriptor_tables(uint32_t, const reshade::api::descriptor_table*) override {}
    void get_descriptor_heap_offset(reshade::api::descriptor_table, uint32_t, uint32_t, reshade::api::descriptor_heap* heap, uint32_t* offset) const override { if (heap) *heap = {0}; if (offset) *offset = 0; }
    void copy_descriptor_tables(uint32_t, const reshade::api::descriptor_table_copy*) override {}
    void update_descriptor_tables(uint32_t, const reshade::api::descriptor_table_update*) override {}
    bool create_query_heap(reshade::api::query_type, uint32_t, reshade::api::query_heap*) override { return false; }
    void destroy_query_heap(reshade::api::query_heap) override {}
    bool get_query_heap_results(reshade::api::query_heap, reshade::api::query_type, uint32_t, uint32_t, void*, uint32_t) override { return false; }
    void set_resource_name(reshade::api::resource, const char*) override {}
    void set_resource_view_name(reshade::api::resource_view, const char*) override {}
    bool create_fence(uint64_t, reshade::api::fence_flags, reshade::api::fence*, void**) override { return false; }
    void destroy_fence(reshade::api::fence) override {}
    uint64_t get_completed_fence_value(reshade::api::fence) const override { return 0; }
    bool wait(reshade::api::fence, uint64_t, uint64_t) override { return false; }
    bool signal(reshade::api::fence, uint64_t) override { return false; }
    bool get_property(reshade::api::device_properties, void*) const override { return false; }
    uint64_t get_resource_view_gpu_address(reshade::api::resource_view) const override { return 0; }
    void get_acceleration_structure_size(reshade::api::acceleration_structure_type, reshade::api::acceleration_structure_build_flags, uint32_t, const reshade::api::acceleration_structure_build_input*, uint64_t*, uint64_t*, uint64_t*) const override {}
    bool get_pipeline_shader_group_handles(reshade::api::pipeline, uint32_t, uint32_t, void*) override { return false; }
};

// A no-op command list: whose device it is and what it is called, nothing recorded.
struct FakeCommandList final : reshade::api::command_list {
    reshade::api::device* dev = nullptr;
    uint64_t native = 0;
    uint64_t get_native() const override { return native; }
    void get_private_data(const uint8_t[16], uint64_t* data) const override { if (data) *data = 0; }
    void set_private_data(const uint8_t[16], const uint64_t) override {}
    reshade::api::device* get_device() override { return dev; }
    void barrier(uint32_t, const reshade::api::resource*, const reshade::api::resource_usage*, const reshade::api::resource_usage*) override {}
    void begin_render_pass2(uint32_t, const reshade::api::render_pass_render_target_desc*, const reshade::api::render_pass_depth_stencil_desc*, reshade::api::render_pass_flags) override {}
    void end_render_pass() override {}
    void bind_render_targets_and_depth_stencil(uint32_t, const reshade::api::resource_view*, reshade::api::resource_view) override {}
    void bind_pipeline(reshade::api::pipeline_stage, reshade::api::pipeline) override {}
    void bind_pipeline_states(uint32_t, const reshade::api::dynamic_state*, const uint32_t*) override {}
    void bind_viewports(uint32_t, uint32_t, const reshade::api::viewport*) override {}
    void bind_scissor_rects(uint32_t, uint32_t, const reshade::api::rect*) override {}
    void push_constants(reshade::api::shader_stage, reshade::api::pipeline_layout, uint32_t, uint32_t, uint32_t, const void*) override {}
    void push_descriptors(reshade::api::shader_stage, reshade::api::pipeline_layout, uint32_t, const reshade::api::descriptor_table_update&) override {}
    void bind_descriptor_tables2(reshade::api::shader_stage, reshade::api::pipeline_layout, uint32_t, uint32_t, const reshade::api::descriptor_table*, uint32_t, const uint32_t*) override {}
    void bind_index_buffer(reshade::api::resource, uint64_t, uint32_t) override {}
    void bind_vertex_buffers(uint32_t, uint32_t, const reshade::api::resource*, const uint64_t*, const uint32_t*) override {}
    void bind_stream_output_buffers(uint32_t, uint32_t, const reshade::api::resource*, const uint64_t*, const uint64_t*, const reshade::api::resource*, const uint64_t*) override {}
    void draw(uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void draw_indexed(uint32_t, uint32_t, uint32_t, int32_t, uint32_t) override {}
    void dispatch(uint32_t, uint32_t, uint32_t) override {}
    void draw_or_dispatch_indirect(reshade::api::indirect_command, reshade::api::resource, uint64_t, uint32_t, uint32_t) override {}
    void copy_resource(reshade::api::resource, reshade::api::resource) override {}
    void copy_buffer_region(reshade::api::resource, uint64_t, reshade::api::resource, uint64_t, uint64_t) override {}
    void copy_buffer_to_texture(reshade::api::resource, uint64_t, uint32_t, uint32_t, reshade::api::resource, uint32_t, const reshade::api::subresource_box*) override {}
    void copy_texture_region(reshade::api::resource, uint32_t, const reshade::api::subresource_box*, reshade::api::resource, uint32_t, const reshade::api::subresource_box*, reshade::api::filter_mode) override {}
    void copy_texture_to_buffer(reshade::api::resource, uint32_t, const reshade::api::subresource_box*, reshade::api::resource, uint64_t, uint32_t, uint32_t) override {}
    void resolve_texture_region(reshade::api::resource, uint32_t, const reshade::api::subresource_box*, reshade::api::resource, uint32_t, uint32_t, uint32_t, uint32_t, reshade::api::format) override {}
    void clear_depth_stencil_view(reshade::api::resource_view, const float*, const uint8_t*, uint32_t, const reshade::api::rect*) override {}
    void clear_render_target_view(reshade::api::resource_view, const float[4], uint32_t, const reshade::api::rect*) override {}
    void clear_unordered_access_view_uint(reshade::api::resource_view, const uint32_t[4], uint32_t, const reshade::api::rect*) override {}
    void clear_unordered_access_view_float(reshade::api::resource_view, const float[4], uint32_t, const reshade::api::rect*) override {}
    void generate_mipmaps(reshade::api::resource_view) override {}
    void begin_query(reshade::api::query_heap, reshade::api::query_type, uint32_t) override {}
    void end_query(reshade::api::query_heap, reshade::api::query_type, uint32_t) override {}
    void copy_query_heap_results(reshade::api::query_heap, reshade::api::query_type, uint32_t, uint32_t, reshade::api::resource, uint64_t, uint32_t) override {}
    void begin_debug_event(const char*, const float[4]) override {}
    void end_debug_event() override {}
    void insert_debug_marker(const char*, const float[4]) override {}
    void dispatch_mesh(uint32_t, uint32_t, uint32_t) override {}
    void dispatch_rays(reshade::api::resource, uint64_t, uint64_t, reshade::api::resource, uint64_t, uint64_t, uint64_t, reshade::api::resource, uint64_t, uint64_t, uint64_t, reshade::api::resource, uint64_t, uint64_t, uint64_t, uint32_t, uint32_t, uint32_t) override {}
    void copy_acceleration_structure(reshade::api::resource_view, reshade::api::resource_view, reshade::api::acceleration_structure_copy_mode) override {}
    void build_acceleration_structure(reshade::api::acceleration_structure_type, reshade::api::acceleration_structure_build_flags, uint32_t, const reshade::api::acceleration_structure_build_input*, reshade::api::resource, uint64_t, reshade::api::resource_view, reshade::api::resource_view, reshade::api::acceleration_structure_build_mode) override {}
    void query_acceleration_structures(uint32_t, const reshade::api::resource_view*, reshade::api::query_heap, reshade::api::query_type, uint32_t) override {}
    void update_buffer_region(const void*, reshade::api::resource, uint64_t, uint64_t) override {}
    void update_texture_region(const reshade::api::subresource_data&, reshade::api::resource, uint32_t, const reshade::api::subresource_box*) override {}
};

}  // namespace fw_test
