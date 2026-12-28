// Replacement for the game's lighting pass 9babe230c3d9b737, the full-screen
// pass over things with ramps and rim lights of their own. What it does less
// of: lighting.glsl.
#version 450 core
#extension GL_ARB_gpu_shader_int64 : enable
#extension GL_ARB_shader_ballot : enable
#extension GL_ARB_shader_group_vote : enable
#extension GL_EXT_shader_image_load_formatted : enable
#extension GL_EXT_texture_shadow_lod : enable
#extension GL_ARB_fragment_shader_interlock : enable
#extension GL_NV_viewport_array2 : enable
#pragma optionNV(fastmath off)

#define OWN_RIMS

layout (binding = 0) uniform sampler2D t_normal;        // normal, material, ramp row
layout (binding = 1) uniform sampler2D t_depth;
layout (binding = 2) uniform samplerBuffer t_ramp_rows; // rim light and ramp of each material
layout (binding = 3) uniform sampler2DArray t_surface;  // 0: reflectance, roughness. 3: occlusion, shadow
layout (binding = 4) uniform sampler2D t_colour;        // colour, occlusion
layout (binding = 5) uniform sampler2DArray t_glow;
layout (binding = 6) uniform sampler2D t_shade;         // w: occlusion
layout (binding = 7) uniform sampler2D t_ambient;
layout (binding = 8) uniform sampler2D t_mask;          // x: wet, y: lights
layout (binding = 9) uniform sampler2D t_ramp;
layout (binding = 10) uniform samplerBuffer t_cells;
layout (binding = 11) uniform samplerBuffer t_point_kinds;
layout (binding = 12) uniform samplerBuffer t_point_places;
layout (binding = 13) uniform samplerBuffer t_points;
layout (binding = 14) uniform sampler2DArray t_shapes;
layout (binding = 15) uniform samplerBuffer t_spots;
layout (binding = 16) uniform samplerBuffer t_spot_kinds;
layout (binding = 17) uniform samplerCube t_sky;
layout (binding = 18) uniform sampler2D t_reflection;

#include "lighting.glsl"
