// Which of the game's vertex shaders draw its characters (skinned) and its GPU scene props, and where their pipelines
// keep what our passes read (docs/recon.md, "Characters and other vertex-shader draws" and "The sun's shadow passes'
// draws"). The add-on asks at each pipeline's creation (addon_pipelines.cpp); tests/draw_pipelines_test.cpp asks the
// same of the captures' own shaders and input layouts (tools/rdc_draw_pipelines.py).
// SPDX-License-Identifier: MIT

#pragma once

#include <reshade_api_pipeline.hpp>

#include <cstddef>
#include <cstdint>
#include <string>

#include "shader_reflection.hpp"

namespace ff7rt {

enum class Draw : uint8_t { none, skinned, gpu_scene };

// Where a skinned or GPU scene pipeline's vertex shader finds what our passes read: the vertex streams' slots and
// offsets from its input layout, the registers of its BoneMatrices or View_PrimitiveSceneData and of its View and
// Primitive constant buffers from reflection.
struct DrawLayout {
  bool ok = false;
  uint32_t pos_slot = 0xFF;                     // ATTRIBUTE0: float3 positions at offset 0 of their own stream
  uint32_t skin_slot = 0xFF, index_at = 0xFF, weight_at = 0xFF, extra_index_at = 0xFF, extra_weight_at = 0xFF;
  uint32_t id_slot = 0xFF, id_offset = 0;       // ATTRIBUTE13 (ATTRIBUTE1 in the shadow passes): the primitive ID
  uint32_t uv_slot = 0xFF, uv_at = 0;           // ATTRIBUTE5: the first UV channel, R16G16_FLOAT
  Binding srv, view, primitive{0xFF, 0};
  Binding mask{0xFF, 0};                        // the pixel shader's Material_Texture2D_5 (a masked material's mask)
};

// What a vertex shader draws, by the names it declares: a character (BoneMatrices: the base pass's, the shadow
// passes' and the depth prepass's; only the base pass's also binds PreviousBoneMatrices, for its motion vectors, so
// keying on that missed every character in the shadow passes until session 16), a GPU scene prop
// (View_PrimitiveSceneData), or neither; and whether it is a shadow depth pass's (ShadowDepthPass).
struct DrawShader {
  Draw draw = Draw::none;
  bool shadow_depth = false;
};
DrawShader ClassifyDrawShader(const void* code, size_t size);

// A skinned or GPU scene pipeline's layout: DrawLayout::ok when our passes can read its draws. When it is not, `why`
// says what is not as we read it (a binding missing, a View member elsewhere, vertex inputs we do not know).
DrawLayout DrawLayoutOf(const ShaderReflection& reflection, Draw draw, uint32_t count,
                        const reshade::api::pipeline_subobject* subobjects, std::string* why);

}  // namespace ff7rt
