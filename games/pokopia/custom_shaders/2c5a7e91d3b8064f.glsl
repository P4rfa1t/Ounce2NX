// Replacement for the game's lighting pass edf290e2520beb9e, the full-screen
// pass over nearly every pixel. What it does less of: lighting.glsl.
#version 450 core
#extension GL_ARB_gpu_shader_int64 : enable
#extension GL_ARB_shader_ballot : enable
#extension GL_ARB_shader_group_vote : enable
#extension GL_EXT_shader_image_load_formatted : enable
#extension GL_EXT_texture_shadow_lod : enable
#extension GL_ARB_fragment_shader_interlock : enable
#extension GL_NV_viewport_array2 : enable
#pragma optionNV(fastmath off)

layout (binding = 0) uniform sampler2D t_normal;        // normal, material, ramp row
layout (binding = 1) uniform sampler2D t_depth;
layout (binding = 2) uniform sampler2DArray t_surface;  // 0: reflectance, roughness. 3: occlusion, shadow
layout (binding = 3) uniform sampler2D t_colour;        // colour, occlusion
layout (binding = 4) uniform sampler2DArray t_glow;
layout (binding = 5) uniform sampler2D t_ambient;
layout (binding = 6) uniform samplerBuffer t_ramp_rows;
layout (binding = 7) uniform sampler2D t_mask;          // x: wet, y: lights
layout (binding = 8) uniform sampler2D t_ramp;
layout (binding = 9) uniform samplerBuffer t_cells;
layout (binding = 10) uniform samplerBuffer t_point_kinds;
layout (binding = 11) uniform samplerBuffer t_point_places;
layout (binding = 12) uniform samplerBuffer t_points;
layout (binding = 13) uniform sampler2DArray t_shapes;
layout (binding = 14) uniform samplerBuffer t_spots;
layout (binding = 15) uniform samplerBuffer t_spot_kinds;
layout (binding = 16) uniform samplerCube t_sky;
layout (binding = 17) uniform sampler2D t_reflection;

#include "lighting.glsl"
