#ifndef TKP_METAL_H
#define TKP_METAL_H
#include "TKP.h"

/* Runtime declarations adapted from Perry CPerryMetal for fork ABI 11.
MIT License

Copyright (c) 2026 Miller Technology

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/// TKPMetalSize, which Metal's methods take and return by value.
typedef struct TKPMetalSize {
    uint64_t width;
    uint64_t height;
    uint64_t depth;
} TKPMetalSize;

/// TKPMetalSizeAndAlign, which a device returns for what a heap would need.
typedef struct TKPMetalSizeAndAlign {
    uint64_t size;
    uint64_t align;
} TKPMetalSizeAndAlign;

/// TKPMetalOrigin, TKPMetalRegion, TKPMetalClearColor, TKPMetalViewport and TKPMetalScissorRect.
typedef struct TKPMetalOrigin {
    uint64_t x, y, z;
} TKPMetalOrigin;

typedef struct TKPMetalRegion {
    TKPMetalOrigin origin;
    TKPMetalSize size;
} TKPMetalRegion;

typedef struct TKPMetalClearColor {
    double red, green, blue, alpha;
} TKPMetalClearColor;

typedef struct TKPMetalViewport {
    double originX, originY, width, height, znear, zfar;
} TKPMetalViewport;

typedef struct TKPMetalScissorRect {
    uint64_t x, y, width, height;
} TKPMetalScissorRect;

typedef struct TKPMetal_texture_descriptor {
    uint32_t texture_type;
    uint32_t pixel_format;
    uint64_t width, height, depth;
    uint64_t mipmap_level_count, sample_count, array_length;
    uint64_t usage;
    uint64_t resource_options;
} TKPMetal_texture_descriptor;

typedef struct TKPMetal_sampler_descriptor {
    uint32_t min_filter, mag_filter, mip_filter;
    uint32_t s_address_mode, t_address_mode, r_address_mode;
    uint32_t border_color;
    bool normalized_coordinates;
    float lod_min_clamp, lod_max_clamp;
    uint32_t max_anisotropy;
    uint32_t compare_function;
} TKPMetal_sampler_descriptor;

typedef struct TKPMetal_stencil_descriptor {
    uint32_t compare_function;
    uint32_t stencil_failure_operation, depth_failure_operation, depth_stencil_pass_operation;
    uint32_t read_mask, write_mask;
} TKPMetal_stencil_descriptor;

typedef struct TKPMetal_depth_stencil_descriptor {
    uint32_t depth_compare_function;
    bool depth_write_enabled;
    TKPMetal_stencil_descriptor front_face_stencil, back_face_stencil;
} TKPMetal_depth_stencil_descriptor;

typedef struct TKPMetal_color_attachment {
    /// 0 for none.
    uint32_t pixel_format;
    bool blending_enabled;
    uint32_t source_rgb_blend_factor, destination_rgb_blend_factor, rgb_blend_operation;
    uint32_t source_alpha_blend_factor, destination_alpha_blend_factor, alpha_blend_operation;
    uint32_t write_mask;
} TKPMetal_color_attachment;

typedef struct TKPMetal_vertex_attribute {
    /// 0 for none.
    uint32_t format, offset, buffer_index;
} TKPMetal_vertex_attribute;

typedef struct TKPMetal_vertex_layout {
    /// UINT32_MAX for a dynamic stride.
    uint32_t stride, step_function, step_rate;
} TKPMetal_vertex_layout;

typedef struct TKPMetal_render_pipeline_descriptor {
    void *vertex_function;
    void *fragment_function;
    TKPMetal_color_attachment color_attachments[8];
    uint32_t depth_attachment_pixel_format, stencil_attachment_pixel_format;
    uint32_t raster_sample_count;
    bool alpha_to_coverage_enabled, alpha_to_one_enabled, rasterization_enabled;
    uint32_t input_primitive_topology;
    bool has_vertex_descriptor;
    TKPMetal_vertex_attribute attributes[31];
    TKPMetal_vertex_layout layouts[31];
} TKPMetal_render_pipeline_descriptor;

typedef struct TKPMetal_pass_attachment {
    void *texture;
    uint64_t level, slice, depth_plane;
    void *resolve_texture;
    uint64_t resolve_level, resolve_slice, resolve_depth_plane;
    uint64_t load_action, store_action;
    /// A colour's red, green, blue and alpha; the depth or stencil in [0].
    double clear[4];
} TKPMetal_pass_attachment;

typedef struct TKPMetal_render_pass_descriptor {
    TKPMetal_pass_attachment color_attachments[8];
    TKPMetal_pass_attachment depth_attachment, stencil_attachment;
    void *visibility_result_buffer;
    uint64_t render_target_width, render_target_height, render_target_array_length;
    uint64_t default_raster_sample_count;
} TKPMetal_render_pass_descriptor;

/// TKPMetalVertexAttribute.
typedef struct TKPMetal_attribute {
    char *name;
    uint32_t attribute_index;
    uint32_t attribute_type;
    bool active, patch_data, patch_control_point_data;
} TKPMetal_attribute;

/// TKPMetalArgument: a pipeline's binding of one stage. A buffer's struct, a
/// member's struct or array, and an array's element struct or array index
/// the reflection's tables, or are -1 for none.
typedef struct TKPMetal_argument {
    char *name;
    /// TKPMetalArgumentType, TKPMetalArgumentAccess.
    uint32_t binding_type, index, access;
    bool active, is_argument;
    uint64_t buffer_alignment, buffer_data_size;
    /// TKPMetalDataType.
    uint32_t buffer_data_type;
    int64_t buffer_struct;
    /// TKPMetalTextureType, TKPMetalDataType.
    uint32_t texture_type, texture_data_type;
    bool is_depth_texture;
    uint32_t array_length;
    uint64_t threadgroup_alignment, threadgroup_data_size;
} TKPMetal_argument;

/// TKPMetalStructType: its members, contiguous in the members table.
typedef struct TKPMetal_struct {
    uint64_t first_member, member_count;
} TKPMetal_struct;

typedef struct TKPMetal_struct_member {
    char *name;
    uint64_t offset;
    uint32_t data_type, argument_index;
    int64_t struct_type, array_type;
} TKPMetal_struct_member;

typedef struct TKPMetal_array_type {
    uint32_t element_type, array_length;
    uint64_t stride;
    uint32_t argument_index_stride;
    int64_t element_struct, element_array;
} TKPMetal_array_type;

/// TKPMetalRenderPipelineReflection and TKPMetalComputePipelineReflection.
typedef struct TKPMetal_reflection {
    TKPMetal_argument *vertex;
    size_t vertex_count;
    TKPMetal_argument *fragment;
    size_t fragment_count;
    TKPMetal_struct *structs;
    size_t struct_count;
    TKPMetal_struct_member *members;
    size_t member_count;
    TKPMetal_array_type *arrays;
    size_t array_count;
    /// A compute pipeline's kernel arguments; none for a render pipeline's.
    TKPMetal_argument *kernel;
    size_t kernel_count;
} TKPMetal_reflection;

/// Metal's device queries.
typedef struct TKPMetal_device_properties {
    uint64_t registry_id;
    uint64_t max_buffer_length;
    TKPMetalSize max_threads_per_threadgroup;
    uint64_t max_threadgroup_memory_length;
    /// 0 discrete, 1 integrated, 2 virtual, 3 CPU, 4 other.
    uint32_t kind;
    bool has_unified_memory;
    uint32_t argument_buffers_support;
    uint32_t read_write_texture_support;
    uint32_t vendor_id;
    uint32_t device_id;
    uint8_t device_uuid[16];
} TKPMetal_device_properties;

typedef void *TKPMetal_handle;
typedef char **TKPMetal_error;

/// One TKPMetalFunctionConstantValues entry: by [[function_constant(index)]]
/// index, or by name where name is not NULL; its TKPMetalDataType and its packed
/// bytes.
typedef struct TKPMetal_function_constant_value {
    const char *name;
    uint32_t index;
    uint32_t data_type;
    const uint8_t *bytes;
    size_t length;
} TKPMetal_function_constant_value;
typedef void (*TKPMetal_handler)(void *context);

/// One TKPMetalArgumentDescriptor, its enums as Metal's raw values. Version 10.
typedef struct TKPMetal_argument_descriptor {
    uint32_t data_type;
    uint32_t index;
    uint32_t array_length;
    uint32_t access;
    uint32_t texture_type;
    uint32_t constant_block_alignment;
} TKPMetal_argument_descriptor;

/** Provider operations. Each encoder_end consumes its handle even on failure.
 * Use encoder_release only to discard an encoder without ending it. */
typedef struct TKPMetalOperations {
    void (*string_free)(char *);

    int64_t (*copy_all_devices)(TKPMetal_handle *devices, size_t capacity, TKPMetal_error);
    void (*device_release)(TKPMetal_handle);
    const char *(*device_name)(TKPMetal_handle);
    void (*device_properties_get)(TKPMetal_handle, TKPMetal_device_properties *);
    bool (*device_supports_family)(TKPMetal_handle, int64_t);
    int (*device_supports_texture_sample_count)(TKPMetal_handle, uint64_t);

    TKPMetal_handle (*device_new_buffer)(TKPMetal_handle, const void *bytes, uint64_t length, uint64_t options,
                                          TKPMetal_error);
    void (*buffer_release)(TKPMetal_handle);
    uint64_t (*buffer_length)(TKPMetal_handle);
    void *(*buffer_contents)(TKPMetal_handle);
    bool (*buffer_did_modify_range)(TKPMetal_handle, uint64_t location, uint64_t length, TKPMetal_error);

    TKPMetal_handle (*device_new_library_with_data)(TKPMetal_handle, const void *, size_t, TKPMetal_error);
    void (*library_release)(TKPMetal_handle);
    size_t (*library_function_names)(TKPMetal_handle, char ***names);
    void (*strings_free)(char **, size_t);
    TKPMetal_handle (*library_new_function_with_name)(TKPMetal_handle, const char *, TKPMetal_error);
    /// Version 9: newFunctionWithName:constantValues:error:.
    TKPMetal_handle (*library_new_function_with_constant_values)(TKPMetal_handle, const char *,
                                                                              const TKPMetal_function_constant_value *,
                                                                              size_t, TKPMetal_error);
    void (*function_release)(TKPMetal_handle);
    const char *(*function_name)(TKPMetal_handle);
    uint32_t (*function_type)(TKPMetal_handle);

    TKPMetal_handle (*device_new_compute_pipeline_state_with_function)(TKPMetal_handle device,
                                                                        TKPMetal_handle function, TKPMetal_error);
    void (*compute_pipeline_release)(TKPMetal_handle);
    uint32_t (*compute_pipeline_max_total_threads_per_threadgroup)(TKPMetal_handle);
    uint32_t (*compute_pipeline_thread_execution_width)(TKPMetal_handle);
    uint32_t (*compute_pipeline_static_threadgroup_memory_length)(TKPMetal_handle);

    TKPMetal_handle (*device_new_command_queue)(TKPMetal_handle, TKPMetal_error);
    void (*command_queue_release)(TKPMetal_handle);
    TKPMetal_handle (*command_queue_command_buffer)(TKPMetal_handle, TKPMetal_error);
    void (*command_buffer_release)(TKPMetal_handle);
    bool (*command_buffer_commit)(TKPMetal_handle, TKPMetal_error);
    bool (*command_buffer_wait_until_scheduled)(TKPMetal_handle, TKPMetal_error);
    bool (*command_buffer_wait_until_completed)(TKPMetal_handle, TKPMetal_error);
    uint32_t (*command_buffer_status)(TKPMetal_handle);
    char *(*command_buffer_error)(TKPMetal_handle);
    bool (*command_buffer_add_scheduled_handler)(TKPMetal_handle, TKPMetal_handler, void *, TKPMetal_error);
    bool (*command_buffer_add_completed_handler)(TKPMetal_handle, TKPMetal_handler, void *, TKPMetal_error);

    TKPMetal_handle (*command_buffer_compute_command_encoder)(TKPMetal_handle, TKPMetal_error);
    void (*compute_encoder_release)(TKPMetal_handle);
    bool (*compute_encoder_set_compute_pipeline_state)(TKPMetal_handle, TKPMetal_handle, TKPMetal_error);
    bool (*compute_encoder_set_buffer)(TKPMetal_handle, TKPMetal_handle buffer, uint64_t offset, uint32_t index,
                                       TKPMetal_error);
    bool (*compute_encoder_set_buffer_offset)(TKPMetal_handle, uint64_t offset, uint32_t index, TKPMetal_error);
    bool (*compute_encoder_set_bytes)(TKPMetal_handle, const void *, size_t, uint32_t index, TKPMetal_error);
    bool (*compute_encoder_set_threadgroup_memory_length)(TKPMetal_handle, uint32_t length, uint32_t index,
                                                          TKPMetal_error);
    bool (*compute_encoder_dispatch_threads)(TKPMetal_handle, TKPMetalSize threads, TKPMetalSize per_group, TKPMetal_error);
    bool (*compute_encoder_dispatch_threadgroups)(TKPMetal_handle, TKPMetalSize groups, TKPMetalSize per_group,
                                                  TKPMetal_error);
    bool (*compute_encoder_end)(TKPMetal_handle, TKPMetal_error);

    TKPMetal_handle (*device_new_texture)(TKPMetal_handle, const TKPMetal_texture_descriptor *, TKPMetal_error);
    void (*texture_release)(TKPMetal_handle);
    void (*texture_descriptor_get)(TKPMetal_handle, TKPMetal_texture_descriptor *);
    bool (*texture_replace_region)(TKPMetal_handle, TKPMetalRegion, uint64_t level, uint64_t slice, const void *bytes,
                                   size_t length, uint64_t bytes_per_row, uint64_t bytes_per_image, TKPMetal_error);
    bool (*texture_get_bytes)(TKPMetal_handle, void *bytes, size_t length, uint64_t bytes_per_row,
                              uint64_t bytes_per_image, TKPMetalRegion, uint64_t level, uint64_t slice, TKPMetal_error);
    TKPMetal_handle (*texture_new_view)(TKPMetal_handle, uint32_t pixel_format, uint32_t texture_type,
                                         uint64_t first_level, uint64_t level_count, uint64_t first_slice,
                                         uint64_t slice_count, TKPMetal_error);
    TKPMetal_handle (*device_new_sampler_state)(TKPMetal_handle, const TKPMetal_sampler_descriptor *,
                                                 TKPMetal_error);
    void (*sampler_state_release)(TKPMetal_handle);
    TKPMetal_handle (*device_new_depth_stencil_state)(TKPMetal_handle, const TKPMetal_depth_stencil_descriptor *,
                                                       TKPMetal_error);
    void (*depth_stencil_state_release)(TKPMetal_handle);
    TKPMetal_handle (*device_new_render_pipeline_state)(TKPMetal_handle,
                                                         const TKPMetal_render_pipeline_descriptor *,
                                                         TKPMetal_error);
    void (*render_pipeline_release)(TKPMetal_handle);

    TKPMetal_handle (*command_buffer_render_command_encoder)(TKPMetal_handle,
                                                              const TKPMetal_render_pass_descriptor *,
                                                              TKPMetal_error);
    void (*render_encoder_release)(TKPMetal_handle);
    bool (*render_encoder_set_render_pipeline_state)(TKPMetal_handle, TKPMetal_handle, TKPMetal_error);
    bool (*render_encoder_set_vertex_buffer)(TKPMetal_handle, TKPMetal_handle, uint64_t, uint32_t, TKPMetal_error);
    bool (*render_encoder_set_vertex_buffer_offset)(TKPMetal_handle, uint64_t, uint32_t, TKPMetal_error);
    bool (*render_encoder_set_vertex_bytes)(TKPMetal_handle, const void *, size_t, uint32_t, TKPMetal_error);
    bool (*render_encoder_set_vertex_texture)(TKPMetal_handle, TKPMetal_handle, uint32_t, TKPMetal_error);
    bool (*render_encoder_set_vertex_sampler_state)(TKPMetal_handle, TKPMetal_handle, uint32_t, TKPMetal_error);
    bool (*render_encoder_set_fragment_buffer)(TKPMetal_handle, TKPMetal_handle, uint64_t, uint32_t, TKPMetal_error);
    bool (*render_encoder_set_fragment_buffer_offset)(TKPMetal_handle, uint64_t, uint32_t, TKPMetal_error);
    bool (*render_encoder_set_fragment_bytes)(TKPMetal_handle, const void *, size_t, uint32_t, TKPMetal_error);
    bool (*render_encoder_set_fragment_texture)(TKPMetal_handle, TKPMetal_handle, uint32_t, TKPMetal_error);
    bool (*render_encoder_set_fragment_sampler_state)(TKPMetal_handle, TKPMetal_handle, uint32_t, TKPMetal_error);
    bool (*render_encoder_set_viewport)(TKPMetal_handle, TKPMetalViewport, TKPMetal_error);
    bool (*render_encoder_set_scissor_rect)(TKPMetal_handle, uint64_t, uint64_t, uint64_t, uint64_t, TKPMetal_error);
    bool (*render_encoder_set_cull_mode)(TKPMetal_handle, uint32_t, TKPMetal_error);
    bool (*render_encoder_set_front_facing_winding)(TKPMetal_handle, uint32_t, TKPMetal_error);
    bool (*render_encoder_set_triangle_fill_mode)(TKPMetal_handle, uint32_t, TKPMetal_error);
    bool (*render_encoder_set_depth_stencil_state)(TKPMetal_handle, TKPMetal_handle, TKPMetal_error);
    bool (*render_encoder_set_stencil_reference_values)(TKPMetal_handle, uint32_t, uint32_t, TKPMetal_error);
    bool (*render_encoder_set_blend_color)(TKPMetal_handle, float, float, float, float, TKPMetal_error);
    bool (*render_encoder_set_depth_bias)(TKPMetal_handle, float, float, float, TKPMetal_error);
    bool (*render_encoder_set_visibility_result_mode)(TKPMetal_handle, uint64_t, uint64_t, TKPMetal_error);
    bool (*render_encoder_draw_primitives)(TKPMetal_handle, uint64_t type, uint32_t start, uint32_t count,
                                           uint32_t instances, uint32_t base_instance, TKPMetal_error);
    bool (*render_encoder_draw_indexed_primitives)(TKPMetal_handle, uint64_t type, uint32_t count,
                                                   uint32_t index_type, TKPMetal_handle index_buffer,
                                                   uint64_t offset, uint32_t instances, int32_t base_vertex,
                                                   uint32_t base_instance, TKPMetal_error);
    bool (*render_encoder_draw_primitives_indirect)(TKPMetal_handle, uint64_t type, TKPMetal_handle, uint64_t,
                                                    TKPMetal_error);
    bool (*render_encoder_draw_indexed_primitives_indirect)(TKPMetal_handle, uint64_t type, uint32_t index_type,
                                                            TKPMetal_handle index_buffer, uint64_t offset,
                                                            TKPMetal_handle indirect, uint64_t indirect_offset,
                                                            TKPMetal_error);
    bool (*render_encoder_end)(TKPMetal_handle, TKPMetal_error);

    TKPMetal_handle (*command_buffer_blit_command_encoder)(TKPMetal_handle, TKPMetal_error);
    void (*blit_encoder_release)(TKPMetal_handle);
    bool (*blit_encoder_copy_buffer_to_buffer)(TKPMetal_handle, TKPMetal_handle, uint64_t, TKPMetal_handle, uint64_t,
                                               uint64_t, TKPMetal_error);
    bool (*blit_encoder_copy_buffer_to_texture)(TKPMetal_handle, TKPMetal_handle source, uint64_t offset,
                                                uint64_t bytes_per_row, uint64_t bytes_per_image, TKPMetalSize size,
                                                TKPMetal_handle texture, uint64_t slice, uint64_t level,
                                                TKPMetalOrigin origin, uint64_t options, TKPMetal_error);
    bool (*blit_encoder_copy_texture_to_buffer)(TKPMetal_handle, TKPMetal_handle texture, uint64_t slice,
                                                uint64_t level, TKPMetalOrigin origin, TKPMetalSize size,
                                                TKPMetal_handle buffer, uint64_t offset, uint64_t bytes_per_row,
                                                uint64_t bytes_per_image, uint64_t options, TKPMetal_error);
    bool (*blit_encoder_copy_texture_to_texture)(TKPMetal_handle, TKPMetal_handle source, uint64_t slice,
                                                 uint64_t level, TKPMetalOrigin origin, TKPMetalSize size,
                                                 TKPMetal_handle destination, uint64_t destination_slice,
                                                 uint64_t destination_level, TKPMetalOrigin destination_origin,
                                                 TKPMetal_error);
    bool (*blit_encoder_generate_mipmaps)(TKPMetal_handle, TKPMetal_handle, TKPMetal_error);
    bool (*blit_encoder_fill_buffer)(TKPMetal_handle, TKPMetal_handle, uint64_t, uint64_t, uint8_t, TKPMetal_error);
    bool (*blit_encoder_synchronize_resource)(TKPMetal_handle, TKPMetal_handle buffer, TKPMetal_handle texture,
                                              TKPMetal_error);
    bool (*blit_encoder_end)(TKPMetal_handle, TKPMetal_error);

    int64_t (*function_vertex_attributes)(TKPMetal_handle, TKPMetal_attribute **);
    void (*attributes_free)(TKPMetal_attribute *, size_t);
    bool (*render_pipeline_reflection)(TKPMetal_handle, TKPMetal_reflection *, TKPMetal_error);
    bool (*compute_pipeline_reflection)(TKPMetal_handle, TKPMetal_reflection *, TKPMetal_error);
    void (*reflection_free)(TKPMetal_reflection *);
    bool (*compute_encoder_set_texture)(TKPMetal_handle, TKPMetal_handle, uint32_t, TKPMetal_error);
    /// TKPMetalBarrierScope.
    bool (*compute_encoder_memory_barrier)(TKPMetal_handle, uint64_t, TKPMetal_error);
    bool (*compute_encoder_dispatch_threadgroups_indirect)(TKPMetal_handle, TKPMetal_handle, uint64_t, TKPMetalSize,
                                                                       TKPMetal_error);
    bool (*compute_encoder_set_sampler_state)(TKPMetal_handle, TKPMetal_handle, uint32_t, TKPMetal_error);

    // Version 10: argument buffers. NULL in a library of version 9, which
    // makes no argument encoders.
    TKPMetal_handle (*device_new_argument_encoder_with_arguments)(TKPMetal_handle,
                                                                              const TKPMetal_argument_descriptor *,
                                                                              size_t, TKPMetal_error);
    TKPMetal_handle (*function_new_argument_encoder_with_buffer_index)(TKPMetal_handle, uint32_t,
                                                                                   TKPMetal_error);
    TKPMetal_handle (*argument_encoder_new_for_buffer_at_index)(TKPMetal_handle, uint32_t, TKPMetal_error);
    void (*argument_encoder_release)(TKPMetal_handle);
    uint64_t (*argument_encoder_encoded_length)(TKPMetal_handle);
    uint64_t (*argument_encoder_alignment)(TKPMetal_handle);
    bool (*argument_encoder_set_argument_buffer)(TKPMetal_handle, TKPMetal_handle buffer, uint64_t offset,
                                                            TKPMetal_error);
    bool (*argument_encoder_set_argument_buffer_array_element)(TKPMetal_handle, TKPMetal_handle buffer,
                                                                          uint64_t start_offset, uint64_t element,
                                                                          TKPMetal_error);
    bool (*argument_encoder_set_buffer)(TKPMetal_handle, TKPMetal_handle buffer, uint64_t offset,
                                                   uint32_t index, TKPMetal_error);
    bool (*argument_encoder_set_texture)(TKPMetal_handle, TKPMetal_handle texture, uint32_t index,
                                                    TKPMetal_error);
    bool (*argument_encoder_set_sampler_state)(TKPMetal_handle, TKPMetal_handle sampler, uint32_t index,
                                                          TKPMetal_error);
    void * (*argument_encoder_constant_data)(TKPMetal_handle, uint32_t index, TKPMetal_error);
    uint64_t (*buffer_gpu_address)(TKPMetal_handle);
    uint64_t (*texture_gpu_resource_id)(TKPMetal_handle);
    uint64_t (*sampler_state_gpu_resource_id)(TKPMetal_handle);
    /// useResource:usage:stages: for a buffer or a texture, the other NULL.
    bool (*render_encoder_use_resource)(TKPMetal_handle, TKPMetal_handle buffer, TKPMetal_handle texture,
                                                   uint32_t usage, uint32_t stages, TKPMetal_error);
    bool (*compute_encoder_use_resource)(TKPMetal_handle, TKPMetal_handle buffer, TKPMetal_handle texture,
                                                    uint32_t usage, TKPMetal_error);

    // Version 11: textures over dma-bufs, which the compositor shows without
    // reading them back. NULL in a library of version 10 or before.
    /// A 2D BGRA8 or RGBA8 texture of private storage, one level and sample,
    /// or since the fork's 942fba1 an RGB10A2 or BGR10A2 one, whose memory is
    /// a dma-buf: `dma_buf` gets its seven values (an fd, which the caller
    /// closes, width, height, row stride, offset, DRM fourcc and DRM format
    /// modifier). NULL where the device can't export one or the format has
    /// no dma-buf format; such drawables are read back.
    TKPMetal_handle (*device_new_dma_buf_texture)(TKPMetal_handle, const TKPMetal_texture_descriptor *,
                                                              int64_t * dma_buf, TKPMetal_error);
    TKPMetal_handle (*device_retain)(TKPMetal_handle);
    bool (*device_same)(TKPMetal_handle, TKPMetal_handle);
} TKPMetalOperations;

#define kTKPMetalExtension "org.tunki.metal"
#define kTKPMetalVersion 1
typedef TKP_ENUM(uint32_t, TKPMetalBackend) {
    kTKPMetalNative = 1,
    kTKPMetalAirJITD = 2,
    kTKPMetalVulkan = 3,
};

/** Immutable binding. Keep the platform loaded while any object exists.
 * Release the handle once with operations->device_release after all children.
 * Handles never cross bindings. A NULL operation means unsupported. Failure
 * returns NULL, false or -1 and may write a message through a zeroed error
 * slot. Free that message with string_free. Successful callback registrations
 * borrow their context until the callback fires once. */
typedef struct {
    TKPMetalBackend backend;
    const TKPMetalOperations *operations;
    TKPMetal_handle handle;
} TKPMetalDevice;

/** Darwin providers export TKPMetalOpenDevice. Index zero is the default.
 * The same index identifies the same target across both providers. Failure
 * leaves no owned resources. Operations must remain valid for the module's
 * lifetime. Only a failed open can trigger fallback. */
typedef TKPStatus (*TKPMetalOpen)(uint32_t version, size_t index, TKPMetalDevice *device);

/** A macro to define before a source is compiled. A NULL value is empty. */
typedef struct {
    const char *name;
    const char *value;
} TKPMetalMacro;

/** How to compile a source. Zeroed but for `size`, the defaults: fast math
 * and no macros. */
typedef struct {
    /// sizeof(TKPMetalCompileOptions).
    uint32_t size;
    /// Nonzero to keep to IEEE 754, as MTLMathModeSafe does.
    uint32_t safeMath;
    const TKPMetalMacro *macros;
    size_t macroCount;
    /// A directory, made if need be, in which to keep compiled sources, and
    /// what makes compiling them quicker; NULL to keep nothing. What is in it
    /// is trusted, so no other user should be able to write to it.
    const char *cacheDirectory;
} TKPMetalCompileOptions;

typedef struct {
    uint32_t size;
    uint32_t version;
    TKPStatus (*openDevice)(size_t index, TKPMetalDevice *device);

    /* Added after the first release: check `size` before reading them. */

    /** A library from Metal Shading Language source, for the operations of
     * `device`, which release it. It compiles on the calling thread, which
     * can take seconds. `options` may be NULL. kTKPStatusUnsupported means
     * that nothing here compiles source, kTKPStatusUnavailable that what
     * does could not run, and kTKPStatusInvalid that this source did not
     * compile. Each may write a message, which freeMessage frees, through
     * `message`, which may be NULL. */
    TKPStatus (*newLibraryWithSource)(const TKPMetalDevice *device, const char *source, size_t length,
                                      const TKPMetalCompileOptions *options, TKPMetal_handle *library,
                                      char **message);
    void (*freeMessage)(char *);
} TKPMetalInterface;

/** Darwin providers may export TKPMetalNewLibraryWithSource, for the handles
 * their TKPMetalOpenDevice returns. The message is from malloc. */
typedef TKPStatus (*TKPMetalSourceProvider)(uint32_t version, TKPMetal_handle device, const char *source,
                                            size_t length, const TKPMetalCompileOptions *options,
                                            TKPMetal_handle *library, char **message);

/** Elsewhere libTKPMetalCompiler exports TKPMetalCompileSource, which makes
 * the bytes device_new_library_with_data takes. They and the message are
 * from malloc. */
typedef TKPStatus (*TKPMetalSourceCompiler)(uint32_t version, const char *source, size_t length,
                                            const TKPMetalCompileOptions *options, void **library,
                                            size_t *libraryLength, char **message);
#endif
