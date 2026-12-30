// The fields of stage 5's constants (src/indirect/gi.cpp's LightInputs, PackLightConstants: kLightConstants words), included
// inside a cbuffer's braces by the shaders that read them (gi.hlsl, probes.hlsl, tests/gi_reference.hlsl):
//   cbuffer Constants : register(b0, space99) {
//   #include "light_constants.hlsli"
//   };
// SPDX-License-Identifier: MIT

float normal_bias;     // cm, as the AO's
float normal_scale;    // per cm of distance from the camera
uint rays_and_frame;   // rays a pixel (low 16 bits), the frame (high 16 bits: the sequence's start)
uint out_pitch;        // pixels per row in Out (the tests' form)
uint alpha_records;    // alpha.hlsli's limits
uint alpha_uv_slots;
uint alpha_mask_slots;
uint albedo_tiles;     // albedo.hlsli's
uint section_slots;
uint environment_instances;  // gi_light.hlsli's
uint soup_triangles;
float pre_exposure;    // View_PreExposure
float3 sun_color;      // lux
float sky_on;          // 1: the sky lights; 0: it is black
float3 to_sun;         // normalized
float max_distance;    // cm: a ray's end
uint samples_pitch;    // gi.hlsl's Trace and Reuse: records per row in Samples
