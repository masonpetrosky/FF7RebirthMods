// The game's character and GPU scene draw pipelines (draw_pipelines.hpp).
// SPDX-License-Identifier: MIT

#include "geometry/draw_pipelines.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <vector>

#include "capture/game_passes.hpp"
#include "gpu/dxil_names.hpp"

namespace ff7rt {

using namespace reshade::api;

namespace {

const shader_desc* Shader(const pipeline_subobject& subobject) {
  const auto* s = static_cast<const shader_desc*>(subobject.data);
  return s != nullptr && s->code != nullptr && s->code_size != 0 ? s : nullptr;
}

uint32_t FormatBytes(format f) {
  switch (f) {
    case format::r32g32b32a32_float:
    case format::r32g32b32a32_uint:
    case format::r32g32b32a32_sint:
      return 16;
    case format::r32g32b32_float:
    case format::r32g32b32_uint:
    case format::r32g32b32_sint:
      return 12;
    case format::r32g32_float:
    case format::r32g32_uint:
    case format::r32g32_sint:
    case format::r16g16b16a16_float:
    case format::r16g16b16a16_unorm:
    case format::r16g16b16a16_snorm:
    case format::r16g16b16a16_uint:
    case format::r16g16b16a16_sint:
      return 8;
    case format::r16g16_float:
    case format::r16g16_unorm:
    case format::r16g16_snorm:
    case format::r16g16_uint:
    case format::r16g16_sint:
    case format::r8g8b8a8_unorm:
    case format::r8g8b8a8_snorm:
    case format::r8g8b8a8_uint:
    case format::r8g8b8a8_sint:
    case format::r10g10b10a2_unorm:
    case format::r10g10b10a2_uint:
    case format::b8g8r8a8_unorm:
    case format::r32_float:
    case format::r32_uint:
    case format::r32_sint:
      return 4;
    default:
      return 0;
  }
}

// A disassembled shader's values by their numbers ("  %12 = or i32 %11, 7"), found in one pass over the text.
class Values {
 public:
  explicit Values(const std::string& text) : text_(text) {
    constexpr char kLine[] = "\n  %";
    for (size_t at = text.find(kLine); at != std::string::npos; at = text.find(kLine, at + 1)) {
      const char* const digits = text.c_str() + at + strlen(kLine);
      char* end = nullptr;
      const unsigned long number = std::strtoul(digits, &end, 10);
      if (end == digits || strncmp(end, " = ", 3) != 0 || number >= kMost) continue;
      if (number >= starts_.size()) starts_.resize(number + 1, 0);
      starts_[number] = static_cast<size_t>(end - text.c_str()) + 3;
    }
  }
  // What `name` ("%12") is defined as, without the line's comment; empty for what no line defines.
  std::string Of(const std::string& name) const {
    if (name.size() < 2 || name[0] != '%') return {};
    char* end = nullptr;
    const unsigned long number = std::strtoul(name.c_str() + 1, &end, 10);
    const size_t from = end != name.c_str() + 1 && number < starts_.size() ? starts_[number] : 0;
    if (from == 0) return {};
    const std::string line = text_.substr(from, text_.find('\n', from) - from);
    return line.substr(0, line.find("  ;"));
  }

 private:
  static constexpr unsigned long kMost = 1u << 20;
  const std::string& text_;
  std::vector<size_t> starts_;  // 0: no line
};

// The two operands of `value` when it is the instruction `op` ("fmul fast float "), as they are written.
bool Operands(const std::string& value, const char* op, std::string* first, std::string* second) {
  const size_t from = strlen(op), comma = value.find(", ", from);
  if (value.compare(0, from, op) != 0 || comma == std::string::npos) return false;
  *first = value.substr(from, comma - from);
  *second = value.substr(comma + 2);
  return true;
}

// The arguments of `value` when it is a call of a function whose name starts so, as they are written ("float %12").
std::vector<std::string> Arguments(const std::string& value, const char* function) {
  std::vector<std::string> arguments;
  const size_t name = value.compare(0, 5, "call ") == 0 ? value.find(function) : std::string::npos;
  const size_t open = name != std::string::npos ? value.find('(', name) : std::string::npos;
  const size_t close = value.rfind(')');
  if (open == std::string::npos || close == std::string::npos || close < open) return arguments;
  for (size_t from = open + 1; from <= close;) {
    const size_t comma = std::min(value.find(", ", from), close);
    arguments.push_back(value.substr(from, comma - from));
    from = comma + 2;
  }
  return arguments;
}

std::string LastWord(const std::string& argument) {
  return argument.substr(argument.rfind(' ') + 1);
}
uint32_t LastNumber(const std::string& argument) {
  return static_cast<uint32_t>(std::strtoul(LastWord(argument).c_str(), nullptr, 10));
}

// A texture's red as a shader samples it at a UV it is handed.
struct SampledRed {
  uint32_t reg = 0, space = 0;     // the texture's binding
  uint32_t input = 0, column = 0;  // the UV's: the input element and the first of its two columns
};
bool ReadSample(const Values& values, const std::string& name, SampledRed* red) {
  std::string from, channel;
  if (!Operands(values.Of(name), "extractvalue %dx.types.ResRet.f32 ", &from, &channel) || channel != "0") return false;
  const std::vector<std::string> sample = Arguments(values.Of(from), "@dx.op.sample");
  if (sample.size() < 5) return false;
  const std::vector<std::string> handle = Arguments(values.Of(LastWord(sample[1])), "@dx.op.annotateHandle");
  if (handle.size() < 2) return false;
  const std::vector<std::string> bound = Arguments(values.Of(LastWord(handle[1])), "@dx.op.createHandleFromBinding");
  // Its range is written "{ i32 first, i32 last, i32 space, i8 kind }", or "zeroinitializer"; then the register.
  if (bound.size() != 7 && bound.size() != 4) return false;
  red->space = bound.size() == 7 ? LastNumber(bound[3]) : 0;
  red->reg = LastNumber(bound[bound.size() - 2]);
  const std::vector<std::string> u = Arguments(values.Of(LastWord(sample[3])), "@dx.op.loadInput.f32"),
                                 v = Arguments(values.Of(LastWord(sample[4])), "@dx.op.loadInput.f32");
  if (u.size() < 4 || v.size() < 4 || u[1] != v[1]) return false;
  red->input = LastNumber(u[1]);
  red->column = LastNumber(u[3]);
  return LastNumber(v[3]) == red->column + 1;
}

// Whether `name` is mask + (saturate(strands * mask) - mask) * where, the factors either way round: the three.
struct StrandsOpacity {
  SampledRed mask, strands, where;
};
bool ReadStrands(const Values& values, const std::string& name, StrandsOpacity* of) {
  std::string sum[2], product[2], less[2], both[2];
  if (!Operands(values.Of(name), "fadd fast float ", &sum[0], &sum[1])) return false;
  for (int a = 0; a < 2; ++a) {
    const std::string& mask = sum[a];
    if (!Operands(values.Of(sum[1 - a]), "fmul fast float ", &product[0], &product[1])) continue;
    for (int b = 0; b < 2; ++b) {
      if (!Operands(values.Of(product[b]), "fsub fast float ", &less[0], &less[1]) || less[1] != mask) continue;
      const std::vector<std::string> saturate = Arguments(values.Of(less[0]), "@dx.op.unary.f32");
      if (saturate.size() != 2 || LastNumber(saturate[0]) != 7 ||
          !Operands(values.Of(LastWord(saturate[1])), "fmul fast float ", &both[0], &both[1]))
        continue;
      const std::string& strands = both[0] == mask ? both[1] : both[0];
      if ((both[0] == mask || both[1] == mask) && ReadSample(values, mask, &of->mask) &&
          ReadSample(values, strands, &of->strands) && ReadSample(values, product[1 - b], &of->where))
        return true;
    }
  }
  return false;
}

// The strands' opacity among all that `name` is computed from.
bool FindStrands(const Values& values, const std::string& name, std::set<std::string>* seen, StrandsOpacity* of) {
  if (seen->size() > 500 || !seen->insert(name).second) return false;
  if (ReadStrands(values, name, of)) return true;
  const std::string value = values.Of(name);
  for (size_t at = value.find('%'); at != std::string::npos; at = value.find('%', at + 1)) {
    const size_t end = std::min(value.find_first_not_of("0123456789", at + 1), value.size());
    if (end > at + 1 && FindStrands(values, value.substr(at, end - at), seen, of)) return true;
  }
  return false;
}

// The number of the TEXCOORD that input element `element` is; ~0 for another semantic. The disassembly starts with two
// tables of the inputs, the second in the elements' order (four lines above its first row).
uint32_t TexCoordOf(const std::string& text, uint32_t element) {
  constexpr char kTable[] = "; Input signature:";
  size_t at = text.find(kTable);
  if (at != std::string::npos) at = text.find(kTable, at + 1);
  for (uint32_t line = 0; at != std::string::npos && line < 4 + element; ++line) {
    at = text.find('\n', at);
    if (at != std::string::npos) ++at;
  }
  unsigned number = 0;
  return at != std::string::npos && sscanf_s(text.c_str() + at, "; TEXCOORD %u", &number) == 1 ? number : ~0u;
}

bool ReadModel(const std::string& text, const Values& values, uint8_t* model) {
  // What of `value` stands after `before`, up to `after`; empty when it does not start so.
  const auto operand = [](const std::string& value, const char* before, char after) {
    const size_t from = strlen(before);
    if (value.compare(0, from, before) != 0) return std::string();
    return value.substr(from, value.find(after, from) - from);
  };
  const std::string store = "@dx.op.storeOutput.f32(i32 5, i32 2, i32 0, i8 3, float ";  // SV_Target2's alpha
  const size_t at = text.find(store);
  if (at == std::string::npos) return false;
  const size_t from = at + store.size();
  const std::string scaled = values.Of(text.substr(from, text.find(')', from) - from));
  const std::string whole = values.Of(operand(scaled, "fmul fast float ", ','));
  std::string marks, last;
  if (scaled.find("0x3F70101020000000") == std::string::npos ||
      !Operands(values.Of(operand(whole, "uitofp i32 ", ' ')), "or i32 ", &marks, &last))
    return false;
  uint32_t one = 0, other = 0;
  if (sscanf_s(last.c_str(), "%u", &one) != 1) {
    if (sscanf_s(values.Of(last).c_str(), "select i1 %%%*u, i32 %u, i32 %u", &one, &other) != 2) return false;
    if (IsBodyModel(other & 15u)) one = other;
  }
  *model = static_cast<uint8_t>(one & 15u);
  return true;
}

// ReadCutOut's answer in a word, as FindInText remembers it: the model (31: none), whether there are strands, the
// registers of the mask, the atlas and where it is, and the atlas's UV channel.
bool CutOutWord(const std::string& text, uint32_t* word) {
  const CutOut c = ReadCutOut(text);
  *word = (c.model == DrawLayout::kNoModel ? 31u : c.model) | (c.strands ? 1u : 0u) << 5 | c.mask << 6 | c.atlas << 13 |
          c.where << 20 | c.channel << 27;
  return true;
}
CutOut CutOutOf(uint32_t word) {
  CutOut c;
  if ((word & 31u) != 31u) c.model = static_cast<uint8_t>(word & 31u);
  c.strands = (word >> 5 & 1u) != 0;
  c.mask = word >> 6 & 127u;
  c.atlas = word >> 13 & 127u;
  c.where = word >> 20 & 127u;
  c.channel = word >> 27 & 7u;
  return c;
}

}  // namespace

DrawShader ClassifyDrawShader(const void* code, size_t size) {
  DrawShader shader;
  shader.shadow_depth = ContainsName(code, size, "ShadowDepthPass");
  if (ContainsName(code, size, "BoneMatrices")) shader.draw = Draw::skinned;
  else if (ContainsName(code, size, "View_PrimitiveSceneData")) shader.draw = Draw::gpu_scene;
  return shader;
}

CutOut ReadCutOut(const std::string& text) {
  CutOut c;
  const Values values(text);
  ReadModel(text, values, &c.model);
  const std::string discard = "call void @dx.op.discard(i32 82, i1 ";
  for (size_t at = text.find(discard); at != std::string::npos && !c.strands; at = text.find(discard, at + 1)) {
    const size_t from = at + discard.size();
    std::set<std::string> seen;
    StrandsOpacity of;
    if (!FindStrands(values, text.substr(from, text.find(')', from) - from), &seen, &of)) continue;
    const uint32_t number = TexCoordOf(text, of.strands.input);
    // TEXCOORD0 is the first two UV channels, TEXCOORD1 the next two (Unreal's vertex factories).
    c.strands = TexCoordOf(text, of.mask.input) == 0 && of.mask.column == 0 && of.where.input == of.mask.input &&
                of.where.column == 0 && number < 4 && of.strands.space == of.mask.space &&
                of.where.space == of.mask.space && std::max({of.mask.reg, of.strands.reg, of.where.reg}) < 128;
    if (!c.strands) continue;
    c.mask = of.mask.reg;
    c.atlas = of.strands.reg;
    c.where = of.where.reg;
    c.channel = 2 * number + of.strands.column / 2;
  }
  return c;
}

DrawLayout DrawLayoutOf(const ff7r::Dxc& reflection, Draw draw, uint32_t count, const pipeline_subobject* subobjects,
                        std::string* why) {
  DrawLayout l;
  const shader_desc* vs = nullptr;
  const shader_desc* ps = nullptr;
  const input_element* elements = nullptr;
  uint32_t element_count = 0;
  for (uint32_t i = 0; i < count; ++i) {
    if (subobjects[i].type == pipeline_subobject_type::vertex_shader) vs = Shader(subobjects[i]);
    if (subobjects[i].type == pipeline_subobject_type::pixel_shader) ps = Shader(subobjects[i]);
    if (subobjects[i].type == pipeline_subobject_type::input_layout) {
      elements = static_cast<const input_element*>(subobjects[i].data);
      element_count = subobjects[i].count;
    }
    if (subobjects[i].type == pipeline_subobject_type::rasterizer_state && subobjects[i].data != nullptr)
      l.one_sided = static_cast<const rasterizer_desc*>(subobjects[i].data)->cull_mode != cull_mode::none;
  }
  if (vs == nullptr || elements == nullptr) {
    *why = vs == nullptr ? "no vertex shader" : "no input layout";
    return l;
  }
  uint32_t next[16] = {};
  uint32_t uv_slots[4] = {0xFF, 0xFF, 0xFF, 0xFF}, uv_offsets[4] = {};  // the UV channels, ATTRIBUTE5 to 8
  for (uint32_t i = 0; i < element_count; ++i) {
    const input_element& e = elements[i];
    if (e.buffer_binding >= 16) continue;
    const uint32_t offset = e.offset == 0xFFFFFFFFu ? next[e.buffer_binding] : e.offset;  // append aligned
    next[e.buffer_binding] = offset + FormatBytes(e.format);
    if (e.semantic == nullptr || _stricmp(e.semantic, "ATTRIBUTE") != 0) continue;
    if (e.semantic_index >= 5 && e.semantic_index < 9 && e.format == format::r16g16_float) {
      uv_slots[e.semantic_index - 5] = e.buffer_binding;
      uv_offsets[e.semantic_index - 5] = offset;
    }
    switch (e.semantic_index) {
      case 0:
        if (e.format == format::r32g32b32_float && offset == 0) l.pos_slot = e.buffer_binding;
        break;
      case 3:
        if (e.format == format::r8g8b8a8_uint) l.skin_slot = e.buffer_binding, l.index_at = offset;
        break;
      case 4:
        if (e.format == format::r8g8b8a8_unorm) l.weight_at = offset;
        break;
      case 14:
        if (e.format == format::r8g8b8a8_uint) l.extra_index_at = offset;
        break;
      case 15:
        if (e.format == format::r8g8b8a8_unorm) l.extra_weight_at = offset;
        break;
      case 13:  // the GPU scene's primitive IDs, a stream per instance
        if (e.format == format::r32_uint && e.instance_step_rate != 0)
          l.id_slot = e.buffer_binding, l.id_offset = offset;
        break;
      case 1:  // ... at ATTRIBUTE1 in the shadow passes' position-only vertex shader (a tangent elsewhere)
        if (e.format == format::r32_uint && e.instance_step_rate != 0 && l.id_slot == 0xFF)
          l.id_slot = e.buffer_binding, l.id_offset = offset;
        break;
      default:
        break;
    }
  }
  l.uv_slot = uv_slots[0];
  l.uv_at = uv_offsets[0];
  // Four influences: the extra ones alias the first.
  if (l.extra_index_at == l.index_at || l.extra_weight_at == l.weight_at) l.extra_index_at = l.extra_weight_at = 0xFF;
  // One parse of the shader for all the names (pipelines are created while the game runs).
  const char* names[3] = {draw == Draw::skinned ? "BoneMatrices" : "View_PrimitiveSceneData", "View", "Primitive"};
  ff7r::ResourceInfo infos[3];
  if (!reflection.DescribeResources(vs->code, vs->code_size, names, draw == Draw::skinned ? 3 : 2, infos)) {
    *why = draw == Draw::skinned ? "its vertex shader declares no BoneMatrices, View or Primitive"
                                 : "its vertex shader declares no View_PrimitiveSceneData or View";
    return l;
  }
  l.srv = infos[0].binding;
  l.view = infos[1].binding;
  if (draw == Draw::skinned) l.primitive = infos[2].binding;
  // The View members read where it is bound: its translation (draw_geometry.hlsl) and frame (ViewIdentityOf).
  if (!ViewLayoutMatches(reflection, vs->code, vs->code_size, kViewPreViewTranslation | kViewStateFrameIndex, why))
    return l;
  CutOut cut;  // a character's
  uint32_t word = 0;
  if (ps != nullptr && draw == Draw::skinned &&
      reflection.FindInText(ps->code, ps->code_size, "a character's model and strands", CutOutWord, &word))
    cut = CutOutOf(word);
  l.model = cut.model;
  // A masked material's mask, used when the shader cuts its draws out by it (RecordDraw).
  if (ps != nullptr && ContainsName(ps->code, ps->code_size, "Material_Texture2D_5")) {
    ff7r::ResourceInfo mask;
    if (reflection.DescribeResource(ps->code, ps->code_size, "Material_Texture2D_5", &mask)) {
      l.mask = mask.binding;
      l.cut_out = ff7r::ContainsFunction(ps->code, ps->code_size, "dx.op.discard");
      if (cut.strands && cut.mask == l.mask.reg && l.uv_slot != 0xFF && cut.channel < 4 &&
          uv_slots[cut.channel] == l.uv_slot && uv_offsets[cut.channel] >= l.uv_at) {
        l.strands = {cut.atlas, l.mask.space};
        l.strands_where = {cut.where, l.mask.space};
        l.strands_at = uv_offsets[cut.channel] - l.uv_at;
      }
    }
    ff7r::ResourceInfo fetch;
    ff7r::Binding factory{0xFF, 0};
    uint32_t at = ~0u;
    if (l.mask.reg != 0xFF && l.uv_slot == 0xFF && draw == Draw::gpu_scene &&
        reflection.DescribeResource(vs->code, vs->code_size, "LocalVF_VertexFetch_TexCoordBuffer", &fetch) &&
        reflection.FindConstant(vs->code, vs->code_size, "LocalVF", "LocalVF_VertexFetch_Parameters", &factory, &at) &&
        at == 0) {
      l.uv_fetch = fetch.binding;
      l.vertex_factory = factory;
    }
  }
  l.ok = l.pos_slot != 0xFF && (draw == Draw::skinned ? l.skin_slot != 0xFF && l.weight_at != 0xFF : l.id_slot != 0xFF);
  if (!l.ok)
    *why = l.pos_slot == 0xFF      ? "no float3 positions at ATTRIBUTE0"
           : draw == Draw::skinned ? "no bone indices and weights at ATTRIBUTE3 and 4"
                                   : "no per-instance primitive IDs at ATTRIBUTE13 or 1";
  return l;
}

}  // namespace ff7rt
