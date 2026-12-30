// Offline check of the add-on's own recognition of the game's character (skinned) and GPU scene draw pipelines
// (src/geometry/draw_pipelines.cpp: ClassifyDrawShader and DrawLayoutOf, as the add-on asks them at each pipeline's
// creation) on the captures' own shaders and input layouts (tools/rdc_draw_pipelines.py): every pipeline of the base
// pass and of the shadow passes must be recognized as what it draws, with the shadow pass flag right and a layout our
// passes can read that names the very streams RenderDoc reads for its draws (what the offline tests of the capture
// use). The other pipelines (the depth prepass and the like, never taken) are listed only. Session 16 found what the
// capture tests could not: no character's shadow pass pipeline was recognized in game (their shaders bind no
// PreviousBoneMatrices). Whether it cuts its draws out by their mask (DrawLayout::cut_out) must be what dxcompiler's
// disassembly of its pixel shader says: it reads the mask and discards. And the buffer a prop's vertex shader fetches
// its UVs from with the constants it fetches them by (DrawLayout::uv_fetch, vertex_factory) must be where the
// disassembly of that shader has them, whenever its pixel shader reads a mask. And of a character's section the shading
// model its base pass writes (DrawLayout::model) must be the one the disassembly has, found another way; and the second
// texture that cuts fur out (DrawLayout::strands) the one the material's own names say. draw_pipelines_test <dxcompiler
// folder> <pipelines folder>... Exit code 0 when every base and shadow pipeline is. SPDX-License-Identifier: MIT

#include "geometry/draw_pipelines.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace reshade::api;

std::vector<char> ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::vector<char>((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

const char* Name(ff7rt::Draw d) {
  return d == ff7rt::Draw::skinned ? "skinned" : d == ff7rt::Draw::gpu_scene ? "gpu_scene" : "none";
}

uint32_t Slot(uint32_t v) {
  return v == 255 ? 0xFFu : v;
}  // the reference's 255: none

// Where a shader binds `name` by its disassembly's table of resources ("; name type format dim ID bind count", the bind
// t1, cb2 or t1,space3): register and space; {0xFF, 0} when it declares none.
ff7r::Binding BoundAt(const std::string& disassembly, const std::string& name) {
  std::istringstream lines(disassembly);
  for (std::string line; std::getline(lines, line);) {
    std::istringstream in(line);
    std::string semicolon, what, type, format, dim, id, bind;
    if (!(in >> semicolon >> what >> type >> format >> dim >> id >> bind) || semicolon != ";" || what != name) continue;
    unsigned reg = 0, space = 0;
    const size_t digits = bind.find_first_of("0123456789");
    if (digits == std::string::npos || (type != "texture" && type != "cbuffer")) continue;
    if (sscanf_s(bind.c_str() + digits, "%u,space%u", &reg, &space) >= 1) return {reg, space};
  }
  return {0xFF, 0};
}

// The shading model a base pass pixel shader writes, found another way than the add-on's (which goes back from the
// output): the low four bits of N in the first "or i32 %x, N" that a scale by 1/255 follows, N a number or a value
// chosen between two numbers, then the one that is a body's, else the first; kNoModel where there is none.
uint8_t ModelIn(const std::string& disassembly) {
  const std::regex line(
      "^  (%[0-9]+) = (?:or i32 %[0-9]+, (%?[0-9]+)|select i1 %[0-9]+, i32 ([0-9]+), i32 ([0-9]+)|"
      "fmul fast float %[0-9]+, (0x3F70101020000000))");
  std::map<std::string, uint32_t> chosen;
  uint32_t model = 16;  // of the last `or`: none
  std::istringstream lines(disassembly);
  std::smatch m;
  for (std::string text; std::getline(lines, text);) {
    if (text.compare(0, 3, "  %") != 0 || !std::regex_search(text, m, line)) continue;
    if (m[3].matched) {
      const uint32_t one = std::stoul(m[3]) & 15u, two = std::stoul(m[4]) & 15u;
      chosen[m[1]] = ff7rt::IsBodyModel(two) ? two : one;
    } else if (m[5].matched) {
      if (model < 16) return static_cast<uint8_t>(model);
    } else {
      const std::string n = m[2];
      model = n[0] != '%' ? std::stoul(n) & 15u : chosen.count(n) != 0 ? chosen[n] : 16u;
    }
  }
  return ff7rt::DrawLayout::kNoModel;
}

// Whether a character's cut-out shader has strands, found another way than the add-on's (which goes back from what the
// shader discards by): by the names of its material's textures. The shaders of fur and of cloth like it bind
// Material_Texture2D_8, where the strands are, and the atlas they are in as the last of _20 and _21; no other cut-out
// shader of the captures binds these.
bool StrandsIn(const std::string& disassembly, ff7r::Binding* atlas, ff7r::Binding* where) {
  *where = BoundAt(disassembly, "Material_Texture2D_8");
  *atlas = BoundAt(disassembly, "Material_Texture2D_21");
  if (atlas->reg == 0xFF) *atlas = BoundAt(disassembly, "Material_Texture2D_20");
  return where->reg != 0xFF && atlas->reg != 0xFF;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: draw_pipelines_test <dxcompiler folder> <pipelines folder>...\n");
    return 2;
  }
  const std::filesystem::path dirs[] = {argv[1]};
  ff7r::Dxc reflection;
  std::string error;
  if (!reflection.Initialize(dirs, 1, &error)) {
    std::fprintf(stderr, "reflection: %s\n", error.c_str());
    return 2;
  }
  int failures = 0, checked = 0, others = 0, cut_out = 0, mask_alone = 0, fetched = 0, of_model[16] = {};
  int with_strands = 0;
  uint64_t checked_draws = 0;
  for (int a = 2; a < argc; ++a) {
    const std::filesystem::path folder = argv[a];
    std::ifstream index(folder / "pipelines.txt");
    if (!index) {
      std::printf("WRONG  %s: no pipelines.txt\n", folder.string().c_str());
      ++failures;
      continue;
    }
    const std::string capture = folder.filename().string();
    std::string line;
    while (std::getline(index, line)) {
      std::istringstream in(line);
      uint32_t eid = 0, draws = 0, pos = 0, skin = 0, idx = 0, weight = 0, extra_idx = 0, extra_weight = 0, ids = 0,
               ids_offset = 0, uv = 0;
      std::string pass, kind;
      if (!(in >> eid >> pass >> kind >> draws >> pos >> skin >> idx >> weight >> extra_idx >> extra_weight >> ids >>
            ids_offset >> uv))
        continue;
      const std::string prefix = "e" + std::to_string(eid);
      const std::vector<char> vs = ReadFile(folder / (prefix + "_vs.bin"));
      const std::vector<char> ps = ReadFile(folder / (prefix + "_ps.bin"));
      // The input layout as the game created it.
      std::vector<std::string> semantics;
      std::vector<input_element> elements;
      {
        std::ifstream layout(folder / (prefix + "_layout.txt"));
        std::string semantic;
        uint32_t semantic_index = 0, format_number = 0, slot = 0, offset = 0, per_instance = 0, step_rate = 0;
        while (layout >> semantic >> semantic_index >> format_number >> slot >> offset >> per_instance >> step_rate) {
          semantics.push_back(semantic);
          input_element e;
          e.semantic_index = semantic_index;
          e.format = static_cast<format>(format_number);  // reshade::api::format is DXGI_FORMAT's numbering
          e.buffer_binding = slot;
          e.offset = offset;
          e.instance_step_rate = per_instance != 0 ? step_rate : 0;
          elements.push_back(e);
        }
        for (size_t i = 0; i < elements.size(); ++i) elements[i].semantic = semantics[i].c_str();
      }
      const bool must = pass == "base" || pass == "shadow";
      const ff7rt::Draw expected = kind == "skinned" ? ff7rt::Draw::skinned : ff7rt::Draw::gpu_scene;
      std::string problem;
      if (vs.empty() || elements.empty()) problem = "no vertex shader or input layout dumped";
      ff7rt::DrawShader shader;
      ff7rt::DrawLayout l;
      std::string why;
      if (problem.empty()) {
        shader = ff7rt::ClassifyDrawShader(vs.data(), vs.size());
        if (shader.draw != expected)
          problem = std::string("recognized as ") + Name(shader.draw) + ", not " + Name(expected);
        else if (shader.shadow_depth != (pass == "shadow"))
          problem = shader.shadow_depth ? "taken for a shadow pass's" : "not taken for a shadow pass's";
      }
      if (problem.empty()) {
        shader_desc vs_desc;
        vs_desc.code = vs.data();
        vs_desc.code_size = vs.size();
        shader_desc ps_desc;
        ps_desc.code = ps.data();
        ps_desc.code_size = ps.size();
        std::vector<pipeline_subobject> subobjects;
        subobjects.push_back({pipeline_subobject_type::vertex_shader, 1, &vs_desc});
        if (!ps.empty()) subobjects.push_back({pipeline_subobject_type::pixel_shader, 1, &ps_desc});
        subobjects.push_back(
            {pipeline_subobject_type::input_layout, static_cast<uint32_t>(elements.size()), elements.data()});
        rasterizer_desc raster;
        raster.cull_mode = checked % 2 != 0 ? cull_mode::back : cull_mode::none;
        subobjects.push_back({pipeline_subobject_type::rasterizer_state, 1, &raster});
        l = ff7rt::DrawLayoutOf(reflection, shader.draw, static_cast<uint32_t>(subobjects.size()), subobjects.data(),
                                &why);
        // The streams RenderDoc reads for its draws, with DrawLayoutOf's rule for four influences (the second four's
        // offsets alias the first's).
        uint32_t want_extra_idx = Slot(extra_idx), want_extra_weight = Slot(extra_weight);
        if (want_extra_idx == idx || want_extra_weight == weight) want_extra_idx = want_extra_weight = 0xFF;
        char detail[200];
        if (!l.ok) {
          problem = "its layout is not one our passes read: " + why;
        } else if (l.one_sided != (checked % 2 != 0)) {
          problem = "whether its faces are met from behind is not its rasterizer's";
        } else if (l.pos_slot != pos || l.uv_slot != Slot(uv)) {
          snprintf(detail, sizeof(detail), "positions slot %u (RenderDoc %u), UV slot %u (%u)", l.pos_slot, pos,
                   l.uv_slot, Slot(uv));
          problem = detail;
        } else if (expected == ff7rt::Draw::skinned &&
                   (l.skin_slot != skin || l.index_at != idx || l.weight_at != weight ||
                    l.extra_index_at != want_extra_idx || l.extra_weight_at != want_extra_weight)) {
          snprintf(detail, sizeof(detail),
                   "skin slot %u indices +%u weights +%u, +%u +%u (RenderDoc %u +%u +%u, +%u +%u)", l.skin_slot,
                   l.index_at, l.weight_at, l.extra_index_at, l.extra_weight_at, skin, idx, weight, want_extra_idx,
                   want_extra_weight);
          problem = detail;
        } else if (expected == ff7rt::Draw::gpu_scene && (l.id_slot != Slot(ids) || l.id_offset != ids_offset)) {
          snprintf(detail, sizeof(detail), "primitive IDs slot %u +%u (RenderDoc %u +%u)", l.id_slot, l.id_offset,
                   Slot(ids), ids_offset);
          problem = detail;
        }
        if (problem.empty() && !ps.empty()) {
          std::string text;
          if (!reflection.Disassemble(ps.data(), ps.size(), &text, &why)) {
            problem = "its pixel shader not disassembled: " + why;
          } else {
            const bool reads = text.find("Material_Texture2D_5") != std::string::npos;
            const bool discards = text.find("call void @dx.op.discard") != std::string::npos;
            if (l.cut_out != (reads && discards))
              problem = std::string(l.cut_out ? "taken" : "not taken") + " as cut out by its mask; the shader reads " +
                        (reads ? "it" : "none") + " and discards " + (discards ? "pixels" : "none");
            cut_out += l.cut_out;
            mask_alone += reads && !discards;
            if (problem.empty() && expected == ff7rt::Draw::skinned) {
              const uint8_t model = pass == "base" ? ModelIn(text) : ff7rt::DrawLayout::kNoModel;
              if (l.model != model || (pass == "base" && model > 15)) {
                snprintf(detail, sizeof(detail), "taken as of shading model %u, its text says %u", l.model, model);
                problem = detail;
              } else if (model < 16) {
                ++of_model[model];
              }
              // Their UVs are the third channel (ATTRIBUTE7), eight bytes behind the first in every such mesh.
              ff7r::Binding atlas, where;
              const bool strands = l.cut_out && StrandsIn(text, &atlas, &where);
              if (problem.empty() &&
                  (strands != (l.strands_at != ff7rt::DrawLayout::kNoStrands) ||
                   (strands && (l.strands_at != 8 || l.strands.reg != atlas.reg || l.strands_where.reg != where.reg ||
                                l.strands.space != atlas.space || l.strands_where.space != where.space)))) {
                snprintf(detail, sizeof(detail), "strands at t%u where t%u says, UVs +%d; its names say t%u and t%u",
                         l.strands.reg, l.strands_where.reg, static_cast<int>(l.strands_at), atlas.reg, where.reg);
                problem = detail;
              }
              with_strands += strands;
            }
            if (problem.empty() && expected == ff7rt::Draw::gpu_scene) {
              std::string fetch;
              if (!reflection.Disassemble(vs.data(), vs.size(), &fetch, &why)) {
                problem = "its vertex shader not disassembled: " + why;
              } else {
                constexpr ff7r::Binding kNone = {0xFF, 0};
                const bool wanted = reads && l.uv_slot == 0xFF;
                const ff7r::Binding uvs = wanted ? BoundAt(fetch, "LocalVF_VertexFetch_TexCoordBuffer") : kNone;
                const ff7r::Binding factory = wanted ? BoundAt(fetch, "LocalVF") : kNone;
                const auto same = [](const ff7r::Binding& x, const ff7r::Binding& y) {
                  return x.reg == y.reg && x.space == y.space;
                };
                if (!same(l.uv_fetch, uvs) || !same(l.vertex_factory, factory)) {
                  snprintf(detail, sizeof(detail),
                           "UVs fetched from t%u by b%u, its vertex shader has them at t%u, b%u", l.uv_fetch.reg,
                           l.vertex_factory.reg, uvs.reg, factory.reg);
                  problem = detail;
                } else if (wanted && !l.has_uvs()) {
                  problem = "no UVs for its mask";
                }
                fetched += wanted && l.has_uvs();
              }
            }
          }
        }
      }
      if (!must) {
        ++others;
        std::printf("       %s %u %-6s %-9s (%u draws, never taken): %s\n", capture.c_str(), eid, pass.c_str(),
                    kind.c_str(), draws, problem.empty() ? "recognized, its layout read" : problem.c_str());
        continue;
      }
      ++checked;
      checked_draws += draws;
      if (!problem.empty()) ++failures;
      std::printf("%-6s %s %u %-6s %-9s (%u draws): %s\n", problem.empty() ? "ok" : "WRONG", capture.c_str(), eid,
                  pass.c_str(), kind.c_str(), draws,
                  problem.empty() ? (l.extra_index_at != 0xFF ? "recognized, its layout read (8 influences)"
                                                              : "recognized, its layout read")
                                  : problem.c_str());
    }
  }
  std::printf(
      "base pass and shadow pass pipelines: %d (%llu draws), %d wrong; others listed: %d; cut out by their "
      "mask: %d, that read one and keep every pixel: %d; props' whose vertex shader fetches the UVs for it: %d\n",
      checked, static_cast<unsigned long long>(checked_draws), failures, others, cut_out, mask_alone, fetched);
  std::printf("characters' sections by the shading model they write:");
  for (int m = 0; m < 16; ++m)
    if (of_model[m] != 0) std::printf(" %d of model %d;", of_model[m], m);
  std::printf("\ncharacters' pipelines cut out by strands too: %d\n", with_strands);
  std::printf("%s\n", failures == 0 && checked != 0 ? "PASS" : "FAIL");
  return failures == 0 && checked != 0 ? 0 : 1;
}
