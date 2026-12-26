#pragma once
// No-op reshade::api::device stub shared by add-on unit tests that only override a few methods.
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

}  // namespace fw_test
