// Which of the game's vertex shaders draw its characters (skinned) and its GPU scene props, and where their pipelines
// keep what our passes read (docs/recon.md, "Characters and other vertex-shader draws" and "The sun's shadow passes'
// draws"). The add-on asks at each pipeline's creation (addon_pipelines.cpp); tests/draw_pipelines_test.cpp asks the
// same of the captures' own shaders and input layouts (tools/rdc_draw_pipelines.py).
// SPDX-License-Identifier: MIT

#pragma once

#include <cstddef>
#include <cstdint>
#include <reshade_api_pipeline.hpp>
#include <string>

#include "common/dxc.hpp"

namespace ff7rt {

enum class Draw : uint8_t { none, skinned, gpu_scene };

// Where a skinned or GPU scene pipeline's vertex shader finds what our passes read: the vertex streams' slots and
// offsets from its input layout, the registers of its BoneMatrices or View_PrimitiveSceneData and of its View and
// Primitive constant buffers from reflection.
struct DrawLayout {
  bool ok = false;
  uint32_t pos_slot = 0xFF;  // ATTRIBUTE0: float3 positions at offset 0 of their own stream
  uint32_t skin_slot = 0xFF, index_at = 0xFF, weight_at = 0xFF, extra_index_at = 0xFF, extra_weight_at = 0xFF;
  uint32_t id_slot = 0xFF, id_offset = 0;  // ATTRIBUTE13 (ATTRIBUTE1 in the shadow passes): the primitive ID
  uint32_t uv_slot = 0xFF, uv_at = 0;      // ATTRIBUTE5: a character's first UV channel, R16G16_FLOAT
  ff7r::Binding srv, view, primitive{0xFF, 0};
  ff7r::Binding mask{0xFF, 0};  // the pixel shader's Material_Texture2D_5 (a masked material's mask)
  bool cut_out = false;         // ... by which it can throw pixels away (the eyes' reads one and throws none away)
  // A character's fur, and cloth of the same material, has a second texture in its opacity (CutOut): the atlas its
  // tufts are in and the texture that says where they are, and how far a vertex's UVs for the atlas lie behind its
  // first ones, in the same stream. kNoStrands: the mask alone cuts it out.
  static constexpr uint32_t kNoStrands = 0xFFFFFFFFu;
  ff7r::Binding strands{0xFF, 0}, strands_where{0xFF, 0};
  uint32_t strands_at = kNoStrands;
  // The shading model a character's pixel shader writes, which tells its hair from what else has a mask (alpha.hlsli,
  // kAlphaClothes), and a person or a creature from other skinned meshes (IsBodyModel). kNoModel: it writes none (a
  // depth pass's).
  static constexpr uint8_t kNoModel = 0xFF, kHairModel = 7;
  uint8_t model = kNoModel;
  // A prop's UVs are no vertex input: its vertex shader fetches them (Unreal's LocalVF) from the buffer
  // LocalVF_VertexFetch_TexCoordBuffer, by LocalVF_VertexFetch_Parameters at the start of the constant buffer LocalVF:
  // .y the channels a vertex has, .w the first vertex. Known for a pipeline with a mask.
  ff7r::Binding uv_fetch{0xFF, 0}, vertex_factory{0xFF, 0};
  bool has_uvs() const { return uv_slot != 0xFF || (uv_fetch.reg != 0xFF && vertex_factory.reg != 0xFF); }
  // Whether what it draws is a person's or a creature's own: skin, hair or eyes, or fur (Cait Sith's moogle has nothing
  // else).
  bool of_body() const;
  // Its rasterizer leaves out faces seen from behind.
  bool one_sided = false;
};

// The shading models of a person's or a creature's own surfaces: skin (3, and 5 with a subsurface profile), hair (7)
// and eyes (9), as in surface_rays.hlsli's IsBody.
constexpr bool IsBodyModel(uint32_t model) {
  return model == 3 || model == 5 || model == DrawLayout::kHairModel || model == 9;
}
inline bool DrawLayout::of_body() const {
  return IsBodyModel(model) || strands_at != kNoStrands;
}

// What a vertex shader draws, by the names it declares: a character (BoneMatrices: the base pass's, the shadow
// passes' and the depth prepass's; only the base pass's also binds PreviousBoneMatrices, for its motion vectors, so
// keying on that missed every character in the shadow passes until session 16), a GPU scene prop
// (View_PrimitiveSceneData), or neither; and whether it is a shadow depth pass's (ShadowDepthPass).
struct DrawShader {
  Draw draw = Draw::none;
  bool shadow_depth = false;
};
DrawShader ClassifyDrawShader(const void* code, size_t size);

// What a character's pixel shader is, and what it does with its opacity, from its disassembled text.
struct CutOut {
  // The shading model the base pass's writes: the low four bits of G-buffer B's alpha, (model | marks) / 255. It is a
  // constant in all of the game's but one, which chooses between two by a mask (Cait Sith's, skin or fur): then a
  // body's, if either is. kNoModel when it writes no G-buffer.
  uint8_t model = DrawLayout::kNoModel;
  // Whether the opacity it tests is mask * lerp(1, strands, where) instead of the mask alone: the registers of the
  // three, and the UV channel the strands are sampled at (the other two at the first).
  bool strands = false;
  uint32_t mask = 0, atlas = 0, where = 0, channel = 0;
};
CutOut ReadCutOut(const std::string& text);

// A skinned or GPU scene pipeline's layout: DrawLayout::ok when our passes can read its draws. When it is not, `why`
// says what is not as we read it (a binding missing, a View member elsewhere, vertex inputs we do not know).
DrawLayout DrawLayoutOf(const ff7r::Dxc& reflection, Draw draw, uint32_t count,
                        const reshade::api::pipeline_subobject* subobjects, std::string* why);

}  // namespace ff7rt
