// Offline check of the add-on's own recognition of the game's character (skinned) and GPU scene draw pipelines
// (src/draw_pipelines.cpp: ClassifyDrawShader and DrawLayoutOf, as the add-on asks them at each pipeline's creation) on
// the captures' own shaders and input layouts (tools/rdc_draw_pipelines.py): every pipeline of the base pass and of the
// shadow passes must be recognized as what it draws, with the shadow pass flag right and a layout our passes can read
// that names the very streams RenderDoc reads for its draws (what the offline tests of the capture use). The other
// pipelines (the depth prepass and the like, never taken) are listed only. Session 16 found what the capture tests
// could not: no character's shadow pass pipeline was recognized in game (their shaders bind no PreviousBoneMatrices).
// draw_pipelines_test <dxcompiler folder> <pipelines folder>... Exit code 0 when every base and shadow pipeline is.
// SPDX-License-Identifier: MIT

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "draw_pipelines.hpp"

namespace {

using namespace reshade::api;

std::vector<char> ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::vector<char>((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

const char* Name(ff7rt::Draw d) {
  return d == ff7rt::Draw::skinned ? "skinned" : d == ff7rt::Draw::gpu_scene ? "gpu_scene" : "none";
}

uint32_t Slot(uint32_t v) { return v == 255 ? 0xFFu : v; }  // the reference's 255: none

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: draw_pipelines_test <dxcompiler folder> <pipelines folder>...\n");
    return 2;
  }
  const std::filesystem::path dirs[] = {argv[1]};
  ff7rt::ShaderReflection reflection;
  std::string error;
  if (!reflection.Initialize(dirs, 1, &error)) {
    std::fprintf(stderr, "reflection: %s\n", error.c_str());
    return 2;
  }
  int failures = 0, checked = 0, others = 0;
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
        subobjects.push_back({pipeline_subobject_type::input_layout, static_cast<uint32_t>(elements.size()),
                              elements.data()});
        l = ff7rt::DrawLayoutOf(reflection, shader.draw, static_cast<uint32_t>(subobjects.size()), subobjects.data(),
                                &why);
        // The streams RenderDoc reads for its draws, with DrawLayoutOf's rule for four influences (the second four's
        // offsets alias the first's).
        uint32_t want_extra_idx = Slot(extra_idx), want_extra_weight = Slot(extra_weight);
        if (want_extra_idx == idx || want_extra_weight == weight) want_extra_idx = want_extra_weight = 0xFF;
        char detail[200];
        if (!l.ok) {
          problem = "its layout is not one our passes read: " + why;
        } else if (l.pos_slot != pos || l.uv_slot != Slot(uv)) {
          snprintf(detail, sizeof(detail), "positions slot %u (RenderDoc %u), UV slot %u (%u)", l.pos_slot, pos,
                   l.uv_slot, Slot(uv));
          problem = detail;
        } else if (expected == ff7rt::Draw::skinned &&
                   (l.skin_slot != skin || l.index_at != idx || l.weight_at != weight ||
                    l.extra_index_at != want_extra_idx || l.extra_weight_at != want_extra_weight)) {
          snprintf(detail, sizeof(detail), "skin slot %u indices +%u weights +%u, +%u +%u (RenderDoc %u +%u +%u, +%u +%u)",
                   l.skin_slot, l.index_at, l.weight_at, l.extra_index_at, l.extra_weight_at, skin, idx, weight,
                   want_extra_idx, want_extra_weight);
          problem = detail;
        } else if (expected == ff7rt::Draw::gpu_scene && (l.id_slot != Slot(ids) || l.id_offset != ids_offset)) {
          snprintf(detail, sizeof(detail), "primitive IDs slot %u +%u (RenderDoc %u +%u)", l.id_slot, l.id_offset,
                   Slot(ids), ids_offset);
          problem = detail;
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
  std::printf("base pass and shadow pass pipelines: %d (%llu draws), %d wrong; others listed: %d\n", checked,
              static_cast<unsigned long long>(checked_draws), failures, others);
  std::printf("%s\n", failures == 0 && checked != 0 ? "PASS" : "FAIL");
  return failures == 0 && checked != 0 ? 0 : 1;
}
