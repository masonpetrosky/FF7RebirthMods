// SPDX-License-Identifier: MIT

#include "water/water_patch.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>
#include <sstream>
#include <utility>

#include "gpu/dxil_names.hpp"

namespace ff7rt::water_patch {
namespace {

bool Fail(std::string* why, std::string what) {
  if (why != nullptr) *why = std::move(what);
  return false;
}

struct Ir {
  std::vector<std::string> lines;
  std::map<std::string, size_t> def;
  std::map<std::string, std::vector<size_t>> uses;
};

std::vector<std::string> Names(const std::string& line) {
  std::vector<std::string> out;
  for (size_t i = line.find('%'); i != std::string::npos; i = line.find('%', i + 1)) {
    size_t j = i + 1;
    while (j < line.size() && (std::isalnum(static_cast<unsigned char>(line[j])) || line[j] == '_' || line[j] == '.'))
      ++j;
    if (j > i + 1) out.push_back(line.substr(i, j - i));
  }
  return out;
}

std::string Defined(const std::string& line) {
  if (line.rfind("  %", 0) != 0) return "";
  const size_t eq = line.find(" = ");
  return eq == std::string::npos ? "" : line.substr(2, eq - 2);
}

Ir Parse(const std::string& text) {
  Ir ir;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    ir.lines.push_back(line);
  }
  for (size_t i = 0; i < ir.lines.size(); ++i) {
    const std::string d = Defined(ir.lines[i]);
    if (!d.empty()) ir.def[d] = i;
    for (const std::string& n : Names(ir.lines[i]))
      if (n != d) ir.uses[n].push_back(i);
  }
  return ir;
}

std::string Join(const std::vector<std::string>& lines) {
  std::string out;
  for (const std::string& line : lines) {
    out += line;
    out += '\n';
  }
  return out;
}

bool Binary(const std::string& line, const char* op, std::string* a, std::string* b) {
  const size_t eq = line.find(" = ");
  if (eq == std::string::npos || line.compare(eq + 3, std::string(op).size() + 1, std::string(op) + " ") != 0)
    return false;
  const size_t type = line.find(" float ", eq);
  if (type == std::string::npos) return false;
  const std::string operands = line.substr(type + 7);
  const size_t comma = operands.find(", ");
  if (comma == std::string::npos) return false;
  *a = operands.substr(0, comma);
  *b = operands.substr(comma + 2);
  const size_t end = b->find_first_of(" ,");
  if (end != std::string::npos) b->resize(end);
  return true;
}

struct Use {
  size_t line;
  std::string defined, other;
};

std::vector<Use> BinaryUses(const Ir& ir, const std::string& value, const char* op, int position) {
  std::vector<Use> out;
  const auto it = ir.uses.find(value);
  if (it == ir.uses.end()) return out;
  for (const size_t i : it->second) {
    std::string a, b;
    if (!Binary(ir.lines[i], op, &a, &b)) continue;
    if ((position == 0 ? a : b) == value) out.push_back({i, Defined(ir.lines[i]), position == 0 ? b : a});
  }
  return out;
}

std::vector<size_t> UsesWith(const Ir& ir, const std::string& value, const char* marker) {
  std::vector<size_t> out;
  const auto it = ir.uses.find(value);
  if (it == ir.uses.end()) return out;
  for (const size_t i : it->second)
    if (ir.lines[i].find(marker) != std::string::npos) out.push_back(i);
  return out;
}

std::string OnlyUseWith(const Ir& ir, const std::string& value, const char* marker) {
  const std::vector<size_t> uses = UsesWith(ir, value, marker);
  return uses.size() == 1 ? Defined(ir.lines[uses[0]]) : std::string();
}

bool ReplaceOperand(std::string& line, const std::string& operand, const std::string& with) {
  for (size_t at = line.find(operand); at != std::string::npos; at = line.find(operand, at + 1)) {
    const size_t end = at + operand.size();
    if (at == 0 || line[at - 1] != ' ') continue;
    if (end < line.size() && line[end] != ',' && line[end] != ')' && line[end] != ' ') continue;
    line.replace(at, operand.size(), with);
    return true;
  }
  return false;
}

// Parse resource binding from the disassembly comment table.
// Handles both bounded ("... T10 t10 1") and unbounded ("... T37 t0,space1unbounded").
bool Bind(const Ir& ir, const std::string& name, char* letter, uint32_t* reg, uint32_t* space) {
  for (const std::string& line : ir.lines) {
    if (line.rfind("; ", 0) != 0) continue;
    std::istringstream in(line.substr(2));
    std::vector<std::string> words;
    for (std::string w; in >> w;) words.push_back(w);
    if (words.size() < 6 || words[0] != name) continue;
    // Find the HLSL Bind column (e.g. "t10", "t0,space1", "t0,space1unbounded").
    for (size_t i = words.size(); i-- > 4;) {
      const std::string& w = words[i];
      if (w.size() >= 2 && (w[0] == 't' || w[0] == 'u') && std::isdigit(static_cast<unsigned char>(w[1]))) {
        *letter = w[0];
        *reg = static_cast<uint32_t>(std::stoul(w.substr(1)));
        const size_t s = w.find(",space");
        *space = s == std::string::npos ? 0 : static_cast<uint32_t>(std::stoul(w.substr(s + 6)));
        return true;
      }
    }
  }
  return false;
}

// Find SV_Position's input signature ID from metadata: `!76 = !{i32 5, !"SV_Position", ...}`
bool FindSvPositionSigId(const Ir& ir, int* sig_id) {
  for (const std::string& line : ir.lines) {
    if (line.find("!\"SV_Position\"") == std::string::npos) continue;
    const size_t open = line.find("!{i32 ");
    if (open == std::string::npos) continue;
    *sig_id = std::atoi(line.c_str() + open + 6);
    return true;
  }
  return false;
}

// Find `@dx.op.loadInput.f32(i32 4, i32 <sig_id>, i32 0, i8 <col>, i32 undef)`.
std::string FindLoadInput(const Ir& ir, int sig_id, int col, size_t* line_idx = nullptr) {
  const std::string pat =
      "@dx.op.loadInput.f32(i32 4, i32 " + std::to_string(sig_id) + ", i32 0, i8 " + std::to_string(col) + ", ";
  for (size_t i = 0; i < ir.lines.size(); ++i) {
    if (ir.lines[i].find(pat) != std::string::npos) {
      if (line_idx != nullptr) *line_idx = i;
      return Defined(ir.lines[i]);
    }
  }
  return "";
}

// Parse the 3 coordinate float operands of `@dx.op.sampleLevel.f32(i32 62, %dx.types.Handle ..., %dx.types.Handle ...,
// float X, float Y, float Z, ...)`.
bool ParseSampleLevelCoords(const std::string& line, std::string coords[3]) {
  const size_t call = line.find("@dx.op.sampleLevel.f32(");
  if (call == std::string::npos) return false;
  size_t pos = line.find(", float ", call);
  for (int c = 0; c < 3; ++c) {
    if (pos == std::string::npos) return false;
    const size_t start = pos + 8;
    const size_t comma = line.find(',', start);
    if (comma == std::string::npos) return false;
    coords[c] = line.substr(start, comma - start);
    pos = line.find(", float ", comma);
  }
  return !coords[0].empty() && !coords[1].empty() && !coords[2].empty();
}

// Find the reflection vector R (3 SSA names) from the first SampleLevel on ReflectionCubemaps.
bool FindReflectionVector(const Ir& ir, std::string refl[3], std::string* why) {
  char letter = 0;
  uint32_t reg = 0, space = 0;
  if (!Bind(ir, "ReflectionCubemaps", &letter, &reg, &space) || letter != 't')
    return Fail(why, "ReflectionCubemaps SRV not declared");
  // Unbounded TextureCube array: `%dx.types.ResBind { i32 <reg>, i32 -1, i32 <space>, i8 0 }`
  const std::string bind_unbounded =
      "%dx.types.ResBind { i32 " + std::to_string(reg) + ", i32 -1, i32 " + std::to_string(space) + ", i8 0 }";
  const std::string bind_single = (reg == 0 && space == 0)
                                      ? "%dx.types.ResBind zeroinitializer"
                                      : "%dx.types.ResBind { i32 " + std::to_string(reg) + ", i32 " +
                                            std::to_string(reg) + ", i32 " + std::to_string(space) + ", i8 0 }";
  std::vector<std::string> annotated;
  for (const std::string& line : ir.lines) {
    if (line.find("@dx.op.createHandleFromBinding(") == std::string::npos) continue;
    if (line.find(bind_unbounded) == std::string::npos && line.find(bind_single) == std::string::npos) continue;
    const std::string h = Defined(line);
    if (h.empty()) continue;
    for (const size_t i : UsesWith(ir, h, "@dx.op.annotateHandle(")) annotated.push_back(Defined(ir.lines[i]));
  }
  if (annotated.empty()) return Fail(why, "ReflectionCubemaps handle not found");
  for (const std::string& h : annotated) {
    for (const size_t i : UsesWith(ir, h, "@dx.op.sampleLevel.f32(")) {
      if (ParseSampleLevelCoords(ir.lines[i], refl)) return true;
    }
  }
  return Fail(why, "ReflectionCubemaps SampleLevel not found");
}

// Find the inline SSR log-space blend: 3 channels each doing
//   FMax(1e-9, ssr_c) -> Log -> fsub(log_ssr, log_cube) -> fmul(diff, ssr_a) -> fadd(..., log_cube) -> Exp
// where all 3 share the same ssr_a.
struct SsrBlend {
  size_t fmax_line[3] = {};
  size_t fmul_line[3] = {};
  std::string ssr_rgb[3];
  std::string ssr_a;
};

bool FindSsrBlend(const Ir& ir, SsrBlend* out, std::string* why) {
  static const std::string kFMax1e9 = "@dx.op.binary.f32(i32 35, float 0x3E112E0BE0000000, float ";
  struct Cand {
    size_t fmax_line = 0;
    size_t fmul_line = 0;
    std::string input;
    std::string alpha;
  };
  std::map<std::string, std::vector<Cand>> by_alpha;

  for (size_t i = 0; i < ir.lines.size(); ++i) {
    const std::string& line = ir.lines[i];
    const size_t at = line.find(kFMax1e9);
    if (at == std::string::npos) continue;
    const size_t start = at + kFMax1e9.size();
    const size_t end = line.find(')', start);
    if (end == std::string::npos) continue;
    const std::string input = line.substr(start, end - start);
    if (input.empty() || input[0] != '%') continue;

    const std::string fmax_def = Defined(line);
    if (fmax_def.empty()) continue;
    const std::string log_def = OnlyUseWith(ir, fmax_def, "@dx.op.unary.f32(i32 23, ");
    if (log_def.empty()) continue;
    const std::vector<Use> subs = BinaryUses(ir, log_def, "fsub", 0);
    if (subs.size() != 1) continue;
    // Subtrahend must also be a Log(...).
    const auto sub_def = ir.def.find(subs[0].other);
    if (sub_def == ir.def.end() || ir.lines[sub_def->second].find("@dx.op.unary.f32(i32 23, ") == std::string::npos)
      continue;
    const std::vector<Use> muls = BinaryUses(ir, subs[0].defined, "fmul", 0);
    if (muls.size() != 1) continue;
    const std::string alpha = muls[0].other;
    if (alpha.empty() || alpha[0] != '%') continue;
    const std::vector<Use> adds = BinaryUses(ir, muls[0].defined, "fadd", 0);
    if (adds.size() != 1 || adds[0].other != subs[0].other) continue;
    const std::string exp_def = OnlyUseWith(ir, adds[0].defined, "@dx.op.unary.f32(i32 21, ");
    if (exp_def.empty()) continue;

    by_alpha[alpha].push_back({i, muls[0].line, input, alpha});
  }

  // Pick the alpha group with 3 channels (if multiple exist, pick the last one in the shader — inline SSR is right
  // before the final scene-color sum).
  const std::vector<Cand>* best = nullptr;
  size_t best_line = 0;
  for (const auto& [alpha, cands] : by_alpha) {
    if (cands.size() != 3) continue;
    if (best == nullptr || cands[0].fmax_line > best_line) {
      best = &cands;
      best_line = cands[0].fmax_line;
    }
  }
  if (best == nullptr) return Fail(why, "inline SSR log-space blend (3 channels sharing alpha) not found");
  out->ssr_a = (*best)[0].alpha;
  for (int c = 0; c < 3; ++c) {
    out->fmax_line[c] = (*best)[c].fmax_line;
    out->fmul_line[c] = (*best)[c].fmul_line;
    out->ssr_rgb[c] = (*best)[c].input;
  }
  return true;
}

// Parse attribute group ID matching exact body, e.g. `{ nounwind readonly }`.
int FindAttrGroup(const std::vector<std::string>& lines, const std::string& body) {
  for (const std::string& line : lines) {
    if (line.rfind("attributes #", 0) != 0) continue;
    const size_t eq = line.find(" = ");
    if (eq == std::string::npos) continue;
    if (line.substr(eq + 3) == body) return std::atoi(line.c_str() + 12);
  }
  return -1;
}

// Find the metadata ID referenced by `!<name> = !{!<id>}`.
int FindNamedMdId(const std::vector<std::string>& lines, const std::string& name) {
  const std::string prefix = "!" + name + " = !{!";
  for (const std::string& line : lines) {
    if (line.rfind(prefix, 0) == 0) return std::atoi(line.c_str() + prefix.size());
  }
  return -1;
}

// Find line index of metadata node `!<id> = ...`.
size_t FindMdLine(const std::vector<std::string>& lines, int id) {
  const std::string prefix = "!" + std::to_string(id) + " = ";
  for (size_t i = 0; i < lines.size(); ++i)
    if (lines[i].rfind(prefix, 0) == 0) return i;
  return std::string::npos;
}

int MaxMdId(const std::vector<std::string>& lines) {
  int max_id = 0;
  for (const std::string& line : lines) {
    if (line.size() < 3 || line[0] != '!' || !std::isdigit(static_cast<unsigned char>(line[1]))) continue;
    const int id = std::atoi(line.c_str() + 1);
    if (id > max_id) max_id = id;
  }
  return max_id;
}

// Add our ByteAddressBuffer SRV at (t0, space99) to `!dx.resources` and ensure types/decls exist.
bool AddWaterReflectSrvMetadata(std::vector<std::string>& lines, std::string* why) {
  // 1. Ensure `%struct.ByteAddressBuffer` and `%dx.types.ResRet.i32` types exist.
  bool has_bab_type = false, has_resret_i32 = false;
  size_t type_insert = std::string::npos;
  for (size_t i = 0; i < lines.size(); ++i) {
    if (lines[i].find("%struct.ByteAddressBuffer = type") != std::string::npos) has_bab_type = true;
    if (lines[i].find("%dx.types.ResRet.i32 = type") != std::string::npos) has_resret_i32 = true;
    if (type_insert == std::string::npos && lines[i].rfind("target triple = ", 0) == 0) type_insert = i + 1;
  }
  if (type_insert == std::string::npos) return Fail(why, "target triple not found");

  // 2. Ensure `@dx.op.rawBufferLoad.i32` and `@dx.op.legacyF16ToF32` declarations exist.
  bool has_raw_load_i32 = false, has_f16_to_f32 = false;
  size_t decl_insert = std::string::npos;
  for (size_t i = 0; i < lines.size(); ++i) {
    if (lines[i].find("declare %dx.types.ResRet.i32 @dx.op.rawBufferLoad.i32(") != std::string::npos)
      has_raw_load_i32 = true;
    if (lines[i].find("declare float @dx.op.legacyF16ToF32(") != std::string::npos) has_f16_to_f32 = true;
    if (decl_insert == std::string::npos && lines[i].rfind("attributes #", 0) == 0) decl_insert = i;
  }
  if (decl_insert == std::string::npos) return Fail(why, "attributes section not found");

  const int attr_readonly = FindAttrGroup(lines, "{ nounwind readonly }");
  const int attr_readnone = FindAttrGroup(lines, "{ nounwind readnone }");
  if (attr_readonly < 0 || attr_readnone < 0) return Fail(why, "nounwind readonly/readnone attribute groups not found");

  // 3. Patch `!dx.resources` -> SRV list.
  const int res_id = FindNamedMdId(lines, "dx.resources");
  if (res_id < 0) return Fail(why, "!dx.resources not found");
  const size_t res_line = FindMdLine(lines, res_id);
  if (res_line == std::string::npos) return Fail(why, "!dx.resources node not found");

  // Parse `!4 = !{!5, ...}` (first element is SRVs list, or null).
  const size_t open = lines[res_line].find("!{");
  if (open == std::string::npos) return Fail(why, "malformed !dx.resources node");
  const size_t comma = lines[res_line].find(',', open + 2);
  if (comma == std::string::npos) return Fail(why, "malformed !dx.resources tuple");
  const std::string srv_list_tok = lines[res_line].substr(open + 2, comma - (open + 2));

  const int new_md = MaxMdId(lines) + 1;
  int next_srv_id = 0;
  if (srv_list_tok == "null") {
    const int new_list_md = new_md + 1;
    lines[res_line].replace(open + 2, 4, "!" + std::to_string(new_list_md));
    lines.push_back("!" + std::to_string(new_md) + " = !{i32 0, %struct.ByteAddressBuffer* undef, !\"\", i32 " +
                    std::to_string(kReflectSrvSpace) + ", i32 " + std::to_string(kReflectSrvRegister) +
                    ", i32 1, i32 11, i32 0, null}");
    lines.push_back("!" + std::to_string(new_list_md) + " = !{!" + std::to_string(new_md) + "}");
  } else {
    if (srv_list_tok.size() < 2 || srv_list_tok[0] != '!') return Fail(why, "unexpected SRV list token");
    const int srv_list_id = std::atoi(srv_list_tok.c_str() + 1);
    const size_t srv_list_line = FindMdLine(lines, srv_list_id);
    if (srv_list_line == std::string::npos) return Fail(why, "SRV list metadata node not found");
    // Find max rangeID among existing SRV nodes.
    const std::string& sl = lines[srv_list_line];
    for (size_t p = sl.find('!', sl.find("!{") + 2); p != std::string::npos; p = sl.find('!', p + 1)) {
      const int elem_id = std::atoi(sl.c_str() + p + 1);
      const size_t elem_line = FindMdLine(lines, elem_id);
      if (elem_line == std::string::npos) continue;
      const size_t eopen = lines[elem_line].find("!{i32 ");
      if (eopen == std::string::npos) continue;
      const int rid = std::atoi(lines[elem_line].c_str() + eopen + 6);
      if (rid >= next_srv_id) next_srv_id = rid + 1;
    }
    const size_t close = lines[srv_list_line].rfind('}');
    if (close == std::string::npos) return Fail(why, "malformed SRV list metadata node");
    lines[srv_list_line].insert(close, ", !" + std::to_string(new_md));
    lines.push_back("!" + std::to_string(new_md) + " = !{i32 " + std::to_string(next_srv_id) +
                    ", %struct.ByteAddressBuffer* undef, !\"\", i32 " + std::to_string(kReflectSrvSpace) + ", i32 " +
                    std::to_string(kReflectSrvRegister) + ", i32 1, i32 11, i32 0, null}");
  }

  // Insert declarations before attributes (do this before type_insert so indices stay valid).
  std::vector<std::string> decls;
  if (!has_raw_load_i32) {
    decls.push_back(
        "declare %dx.types.ResRet.i32 @dx.op.rawBufferLoad.i32(i32, %dx.types.Handle, i32, i32, i8, i32) #" +
        std::to_string(attr_readonly));
  }
  if (!has_f16_to_f32) {
    decls.push_back("declare float @dx.op.legacyF16ToF32(i32, i32) #" + std::to_string(attr_readnone));
  }
  if (!decls.empty()) lines.insert(lines.begin() + static_cast<ptrdiff_t>(decl_insert), decls.begin(), decls.end());

  // Insert missing types after target triple.
  std::vector<std::string> types;
  if (!has_resret_i32) types.push_back("%dx.types.ResRet.i32 = type { i32, i32, i32, i32, i32 }");
  if (!has_bab_type) types.push_back("%struct.ByteAddressBuffer = type { i32 }");
  if (!types.empty()) lines.insert(lines.begin() + static_cast<ptrdiff_t>(type_insert), types.begin(), types.end());

  // 4. Ensure ShaderFlags bit 0x10 (EnableRawAndStructuredBuffers) is set in !dx.entryPoints properties.
  const int ep_id = FindNamedMdId(lines, "dx.entryPoints");
  const size_t ep_line = ep_id >= 0 ? FindMdLine(lines, ep_id) : std::string::npos;
  if (ep_line != std::string::npos) {
    // `!44 = !{void ()* @MainPS, !"MainPS", !45, !4, !67}` -> last token is properties node (`!67` or `null`).
    const size_t last_comma = lines[ep_line].rfind(", ");
    const size_t close = lines[ep_line].rfind('}');
    if (last_comma != std::string::npos && close != std::string::npos && close > last_comma + 2) {
      const std::string prop_tok = lines[ep_line].substr(last_comma + 2, close - (last_comma + 2));
      if (prop_tok.size() >= 2 && prop_tok[0] == '!') {
        const size_t prop_line = FindMdLine(lines, std::atoi(prop_tok.c_str() + 1));
        if (prop_line != std::string::npos) {
          static const std::string kFlagKey = "i32 0, i64 ";
          const size_t fk = lines[prop_line].find(kFlagKey);
          if (fk != std::string::npos) {
            const size_t num_start = fk + kFlagKey.size();
            size_t num_end = num_start;
            while (num_end < lines[prop_line].size() &&
                   std::isdigit(static_cast<unsigned char>(lines[prop_line][num_end])))
              ++num_end;
            const uint64_t flags = std::strtoull(lines[prop_line].c_str() + num_start, nullptr, 10);
            if ((flags & 0x10ull) == 0)
              lines[prop_line].replace(num_start, num_end - num_start, std::to_string(flags | 0x10ull));
          } else {
            const size_t pclose = lines[prop_line].rfind('}');
            if (pclose != std::string::npos) lines[prop_line].insert(pclose, ", i32 0, i64 16");
          }
        }
      } else if (prop_tok == "null") {
        const int prop_md = MaxMdId(lines) + 1;
        lines[ep_line].replace(last_comma + 2, 4, "!" + std::to_string(prop_md));
        lines.push_back("!" + std::to_string(prop_md) + " = !{i32 0, i64 16}");
      }
    }
  }

  return true;
}

// Both textures already belong to the translucent base pass. Do the paired
// reads in its pixel shader, where they have the right descriptor heap
// and state. No copy of scene colour or retained reference to a game RTV.
void BindWaterTexture(std::vector<std::string>& ir, const std::string& name, uint32_t reg, uint32_t space) {
  const std::string r = std::to_string(reg);
  const std::string bind =
      reg || space ? "{ i32 " + r + ", i32 " + r + ", i32 " + std::to_string(space) + ", i8 0 }" : "zeroinitializer";
  ir.push_back("  " + name + "0 = call %dx.types.Handle @dx.op.createHandleFromBinding(i32 217, %dx.types.ResBind " +
               bind + ", i32 " + r + ", i1 false)");
  ir.push_back("  " + name + "1 = call %dx.types.Handle @dx.op.annotateHandle(i32 216, %dx.types.Handle " + name +
               "0, %dx.types.ResourceProperties { i32 2, i32 1033 })");
}

// Decode WaterProjection. Weight = edge * saturate(2 - 256 * abs(1 - scene_z / hit_z)).
// Full weight through 1/256 relative error, zero by 1/128 or at a miss. Reject both
// foreground and background. Recover scene radiance using this view's inverse exposure.
bool WaterDetail(const Ir& ir, std::vector<std::string>& code) {
  char kind = 0;
  uint32_t colour = 0, colour_space = 0, depth = 0, depth_space = 0;
  if (!Bind(ir, "TranslucentBasePass_SceneColorCopyTexture", &kind, &colour, &colour_space) || kind != 't' ||
      !Bind(ir, "TranslucentBasePass_SceneTextures_SceneDepthTexture", &kind, &depth, &depth_space) || kind != 't')
    return false;
  const auto add = [&](std::string line) { code.push_back("  %ff7rt_wr_" + line); };
  add("info = extractvalue %dx.types.ResRet.i32 %ff7rt_wr_v, 2");
  add("x = and i32 %ff7rt_wr_info, 8191");
  add("bits = lshr i32 %ff7rt_wr_info, 13");
  add("y = and i32 %ff7rt_wr_bits, 8191");
  add("share0 = lshr i32 %ff7rt_wr_info, 26");
  add("share1 = uitofp i32 %ff7rt_wr_share0 to float");
  add("share = fmul float %ff7rt_wr_share1, 1.562500e-02");
  BindWaterTexture(code, "%ff7rt_wr_depth", depth, depth_space);
  BindWaterTexture(code, "%ff7rt_wr_colour", colour, colour_space);
  add("x1 = add i32 %ff7rt_wr_x, 1");
  add("y1 = add i32 %ff7rt_wr_y, 1");
  add("uv = extractvalue %dx.types.ResRet.i32 %ff7rt_wr_v, 3");
  add("vbits = lshr i32 %ff7rt_wr_uv, 16");
  add("u = call float @dx.op.legacyF16ToF32(i32 131, i32 %ff7rt_wr_uv)");
  add("v1 = call float @dx.op.legacyF16ToF32(i32 131, i32 %ff7rt_wr_vbits)");
  add("u0 = fsub float 1.000000e+00, %ff7rt_wr_u");
  add("v0 = fsub float 1.000000e+00, %ff7rt_wr_v1");
  add("safe = select i1 %ff7rt_wr_hit, float %ff7rt_wr_a, float 1.000000e+00");
  add("scale = fdiv float 1.024000e+03, %ff7rt_wr_safe");
  add("inv0 = extractvalue %dx.types.ResRet.i32 %ff7rt_wr_p0, 1");
  add("inv = bitcast i32 %ff7rt_wr_inv0 to float");
  add("test0 = extractvalue %dx.types.ResRet.i32 %ff7rt_wr_p0, 2");
  add("test = bitcast i32 %ff7rt_wr_test0 to float");
  add("debug = fcmp ogt float %ff7rt_wr_test, 0.000000e+00");

  // Test each texel before interpolation. An occluded tap gives its share to the
  // traced light, never to a different surface or a renormalized neighbour.
  std::string total = "0.000000e+00";
  std::string sums[3] = {total, total, total};
  for (int i = 0; i < 4; ++i) {
    const std::string tap = "t" + std::to_string(i) + "_";
    const std::string v = "%ff7rt_wr_" + tap;
    const std::string x = (i & 1) ? "x1" : "x";
    const std::string y = (i & 2) ? "y1" : "y";
    for (std::string tex : {"depth", "colour"})
      add(tap + tex + " = call %dx.types.ResRet.f32 @dx.op.textureLoad.f32(i32 66, %dx.types.Handle %ff7rt_wr_" + tex +
          "1, i32 0, i32 %ff7rt_wr_" + x + ", i32 %ff7rt_wr_" + y + ", i32 undef, i32 undef, i32 undef, i32 undef)");
    add(tap + "z = extractvalue %dx.types.ResRet.f32 " + v + "depth, 0");
    add(tap + "ratio = fmul float " + v + "z, %ff7rt_wr_scale");
    add(tap + "delta = fsub float 1.000000e+00, " + v + "ratio");
    add(tap + "error = call float @dx.op.unary.f32(i32 6, float " + v + "delta)");
    add(tap + "loss = fmul float " + v + "error, 2.560000e+02");
    add(tap + "falloff = fsub float 2.000000e+00, " + v + "loss");
    add(tap + "match = call float @dx.op.unary.f32(i32 7, float " + v + "falloff)");
    add(tap + "area = fmul float %ff7rt_wr_" + ((i & 1) ? "u" : "u0") + ", %ff7rt_wr_" + ((i & 2) ? "v1" : "v0"));
    add(tap + "valid = fmul float " + v + "match, " + v + "area");
    add(tap + "weight = fmul float " + v + "valid, %ff7rt_wr_share");
    add(tap + "sum = fadd float " + v + "weight, " + total);
    total = v + "sum";
    for (int c = 0; c < 3; ++c) {
      const std::string channel = tap + "rgb"[c];
      const std::string p = v + "rgb"[c];
      add(channel + "_lit = extractvalue %dx.types.ResRet.f32 " + v + "colour, " + std::to_string(c));
      add(channel + "_scene = fmul float " + p + "_lit, %ff7rt_wr_inv");
      add(channel + "_max = call float @dx.op.binary.f32(i32 36, float " + p + "_scene, float 6.500000e+04)");
      add(channel + "_min = call float @dx.op.binary.f32(i32 35, float " + p + "_max, float 0.000000e+00)");
      add(channel + "_part = fmul float " + p + "_min, " + v + "weight");
      add(channel + "_sum = fadd float " + p + "_part, " + sums[c]);
      sums[c] = p + "_sum";
    }
  }
  add("show = fmul float %ff7rt_wr_test, " + total);
  add("other = fsub float 1.000000e+00, " + total);
  for (int i = 0; i < 3; ++i) {
    std::string c(1, "rgb"[i]);
    const std::string p = "%ff7rt_wr_" + c;
    add(c + "_ray = fmul float " + p + "_base, %ff7rt_wr_other");
    add(c + "_blend = fadd float " + p + "_ray, " + sums[i]);
    add(c + " = select i1 %ff7rt_wr_debug, float %ff7rt_wr_show, float " + p + "_blend");
  }
  return true;
}

}  // namespace

bool IsWaterReflectionPS(const void* code, size_t size) {
  return ContainsName(code, size, "TranslucentBasePass_HZBTexture") &&
         ContainsName(code, size, "TranslucentBasePass_SceneColorCopyTexture") &&
         ContainsName(code, size, "ReflectionCubemaps");
}

namespace {

bool KnownWater(const Ir& ir) {
  for (const auto& line : ir.lines)
    if (line == "; shader hash: be5a6f09d4d8abae8e91817af59fd6d9" ||
        line == "; shader hash: a96ecf9656f5b46dca6cecfd6e6ebf91")
      return true;
  return false;
}

// Read opaque depth at the unperturbed pixel. For these reversed-Z projections,
// surface_z / opaque_z - 1 is the distance behind the water in units of
// camera-to-surface distance. Subtract before rounding to half precision.
bool ShoreDepth(const Ir& ir, int id, const std::string& z, std::vector<std::string>& lines) {
  char kind = 0;
  uint32_t depth = 0, space = 0;
  if (!KnownWater(ir) || !Bind(ir, "TranslucentBasePass_SceneTextures_SceneDepthTexture", &kind, &depth, &space) ||
      kind != 't')
    return false;
  std::vector<std::string> code;
  BindWaterTexture(code, "%shore_d", depth, space);
  for (int c = 0; c < 2; ++c) {
    const auto pos = FindLoadInput(ir, id, c);
    if (pos.empty()) return false;
    code.push_back("  %shore_" + std::to_string(c) + " = fptoui float " + pos + " to i32");
  }
  code.push_back(
      "  %shore_tex = call %dx.types.ResRet.f32 @dx.op.textureLoad.f32(i32 66, %dx.types.Handle %shore_d1, "
      "i32 0, i32 %shore_0, i32 %shore_1, i32 undef, i32 undef, i32 undef, i32 undef)");
  code.push_back("  %shore_scene = extractvalue %dx.types.ResRet.f32 %shore_tex, 0");
  code.push_back("  %shore_valid = fcmp ogt float %shore_scene, 0.000000e+00");
  code.push_back("  %shore_safe = select i1 %shore_valid, float %shore_scene, float 1.000000e+00");
  code.push_back("  %shore_diff = fsub float " + z + ", %shore_scene");
  code.push_back("  %shore_frac = fdiv float %shore_diff, %shore_safe");
  code.push_back("  %shore_gap = select i1 %shore_valid, float %shore_frac, float -1.000000e+00");
  for (auto& line : lines) {
    if (line.find("call void @dx.op.storeOutput.f32") == std::string::npos) continue;
    line = Join(code) + "\n" + line;
    return true;
  }
  return false;
}

// Fade the completed RGB (including the environment on a miss) to the
// exposed scene copy. No change to water opacity, other MRTs or fallback.
bool ShoreColour(std::vector<std::string>& lines) {
  int count = 0;
  for (auto& line : lines) {
    const auto start = line.find("call void @dx.op.storeOutput.f32(i32 5, i32 0, i32 0, i8 ");
    if (start == std::string::npos) continue;
    const int c = std::atoi(line.c_str() + line.find(", i8 ", start) + 5);
    if (c >= 3) continue;
    const auto value = line.find(", float ", start) + 8;
    const auto original = line.substr(value, line.find(')', value) - value);
    const std::string v = "%shore_c" + std::to_string(c);
    line.replace(value, original.size(), v);
    std::string prefix;
    if (count++ == 0) {
      prefix =
          "  %shore_src = call %dx.types.ResRet.f32 @dx.op.textureLoad.f32(i32 66, %dx.types.Handle %ff7rt_wr_colour1, "
          "i32 0, i32 %ff7rt_wr_px, i32 %ff7rt_wr_py, i32 undef, i32 undef, i32 undef, i32 undef)\n"
          "  %shore_local = icmp eq i32 %ff7rt_wr_info, 0\n"
          "  %shore_weight = select i1 %shore_local, float %ff7rt_wr_u, float 0.000000e+00\n";
    }
    line = prefix + "  " + v + "_dry = extractvalue %dx.types.ResRet.f32 %shore_src, " + std::to_string(c) + "\n  " +
           v + "_delta = fsub float " + v + "_dry, " + original + "\n  " + v + "_part = fmul float " + v +
           "_delta, %shore_weight\n  " + v + " = fadd float " + original + ", " + v + "_part\n" + line;
  }
  return count == 3;
}

// The two examined materials aim their cubemap at normalize(2*T + abs(N.V)*N)
// before roughness adjustment. A ray must follow T + (N.V)*N instead.
// Recover T = -V + (N.V)*N from the same dot used by the refraction path.
// Restrict to the inspected shaders and check the data flow, not SSA numbers.
void MirrorRay(const Ir& ir, std::vector<std::string>& lines, std::string ray[3]) {
  if (!KnownWater(ir)) return;
  for (const auto& line : ir.lines) {
    if (line.find("@dx.op.dot3.f32(i32 55, float ") == std::string::npos) continue;
    const auto names = Names(line);
    if (names.size() != 7) continue;
    const auto products = BinaryUses(ir, names[0], "fmul", 0);
    if (products.size() < 3) continue;
    std::string extra;
    size_t last = 0;
    for (int c = 0; c < 3; ++c) {
      if (products[c].other != names[c + 1]) break;
      const auto view = ir.def.find(names[c + 4]);
      std::string zero, incident;
      if (view == ir.def.end() || !Binary(ir.lines[view->second], "fsub", &zero, &incident) || zero != "-0.000000e+00")
        break;
      const auto tangent = BinaryUses(ir, products[c].defined, "fadd", 0);
      if (tangent.size() != 1 || tangent[0].other != incident) break;
      const auto scaled = BinaryUses(ir, tangent[0].defined, "fmul", 0);
      if (scaled.size() < 2 || scaled[0].other != "2.000000e+00" || scaled[1].other != "0x3FE8018960000000") break;
      last = std::max(last, tangent[0].line);
      extra += "\n  %ff7rt_mirror" + std::to_string(c) + " = fadd fast float " + tangent[0].defined + ", " +
               products[c].defined;
      if (c == 2) {
        lines[last] += extra;
        for (int i = 0; i < 3; ++i) ray[i] = "%ff7rt_mirror" + std::to_string(i);
        return;
      }
    }
  }
}

bool PatchGbufText(const Ir& ir, std::string& text, std::string* why) {
  int sv_pos_id = -1;
  if (!FindSvPositionSigId(ir, &sv_pos_id)) return Fail(why, "SV_Position input signature not found");

  std::string sv_pos_z = FindLoadInput(ir, sv_pos_id, 2);
  size_t insert_z_after = std::string::npos;
  if (sv_pos_z.empty()) {
    size_t pos_x_line = std::string::npos;
    if (FindLoadInput(ir, sv_pos_id, 0, &pos_x_line).empty()) return Fail(why, "SV_Position.x loadInput not found");
    sv_pos_z = "%ff7rt_wp_z";
    insert_z_after = pos_x_line;
  }

  std::string refl[3];
  if (!FindReflectionVector(ir, refl, why)) return false;

  // Verify the shader writes both SV_Target0 and SV_Target1 and replace their stored values.
  std::vector<std::string> lines = ir.lines;
  int replaced_t0 = 0, replaced_t1 = 0;
  MirrorRay(ir, lines, refl);
  const bool shore = KnownWater(ir);
  for (size_t i = 0; i < lines.size(); ++i) {
    if (lines[i].find("call void @dx.op.storeOutput.f32(i32 5, i32 ") == std::string::npos) continue;
    const size_t sig_pos = lines[i].find("(i32 5, i32 ") + 12;
    const int target = std::atoi(lines[i].c_str() + sig_pos);
    const size_t col_pos = lines[i].find(", i8 ", sig_pos);
    if (col_pos == std::string::npos) continue;
    const int col = std::atoi(lines[i].c_str() + col_pos + 5);
    const size_t val_pos = lines[i].find(", float ", col_pos);
    const size_t val_end = lines[i].find(')', val_pos);
    if (val_pos == std::string::npos || val_end == std::string::npos) continue;

    std::string replacement;
    if (target == 0) {
      if (col == 0) replacement = refl[0];
      else if (col == 1) replacement = refl[1];
      else if (col == 2) replacement = refl[2];
      else if (col == 3) replacement = shore ? "%shore_gap" : "-1.000000e+00";
      else continue;
      ++replaced_t0;
    } else if (target == 1) {
      if (col == 0) replacement = sv_pos_z;
      else if (col == 1 || col == 2) replacement = "0.000000e+00";
      else if (col == 3) replacement = "1.000000e+00";
      else continue;
      ++replaced_t1;
    } else {
      continue;
    }
    lines[i].replace(val_pos + 8, val_end - (val_pos + 8), replacement);
  }
  if (shore && !ShoreDepth(ir, sv_pos_id, sv_pos_z, lines)) return Fail(why, "missing shoreline depth");
  if (replaced_t0 < 4 || replaced_t1 < 4)
    return Fail(why, "expected 2 SV_Target outputs (4 channels each), found t0=" + std::to_string(replaced_t0) +
                         " t1=" + std::to_string(replaced_t1));

  if (insert_z_after != std::string::npos) {
    lines.insert(lines.begin() + static_cast<ptrdiff_t>(insert_z_after + 1),
                 "  %ff7rt_wp_z = call float @dx.op.loadInput.f32(i32 4, i32 " + std::to_string(sv_pos_id) +
                     ", i32 0, i8 2, i32 undef)");
  }

  text = Join(lines);
  return true;
}

bool PatchReflectText(const Ir& ir, std::string& text, std::string* why) {
  int sv_pos_id = -1;
  if (!FindSvPositionSigId(ir, &sv_pos_id)) return Fail(why, "SV_Position input signature not found");

  const std::string sv_pos_x = FindLoadInput(ir, sv_pos_id, 0);
  const std::string sv_pos_y = FindLoadInput(ir, sv_pos_id, 1);
  if (sv_pos_x.empty() || sv_pos_y.empty()) return Fail(why, "SV_Position.xy loadInput not found");

  SsrBlend blend;
  if (!FindSsrBlend(ir, &blend, why)) return false;

  std::vector<std::string> lines = ir.lines;
  // Negative status means the ray escaped. Select the cubemap with zero SSR confidence.
  // Zero status is reserved for fallback, including an invalid scene fit.
  // Select at the original uses: the shader need not define all four values before the first FMax.
  const char* rt_rgb[3] = {"%ff7rt_wr_r", "%ff7rt_wr_g", "%ff7rt_wr_b"};
  for (int c = 0; c < 3; ++c) {
    std::string& colour = lines[blend.fmax_line[c]];
    const std::string selected = std::string(rt_rgb[c]) + "_selected";
    if (!ReplaceOperand(colour, blend.ssr_rgb[c], selected))
      return Fail(why, "failed to replace SSR color operand " + std::to_string(c));
    colour = "  " + selected + " = select i1 %ff7rt_wr_hit, float " + rt_rgb[c] + ", float " + blend.ssr_rgb[c] + "\n" +
             colour;
    if (!ReplaceOperand(lines[blend.fmul_line[c]], blend.ssr_a, "%ff7rt_wr_confidence"))
      return Fail(why, "failed to replace SSR alpha operand " + std::to_string(c));
  }
  std::string& alpha = lines[std::min({blend.fmul_line[0], blend.fmul_line[1], blend.fmul_line[2]})];
  alpha =
      "  %ff7rt_wr_escape = fcmp olt float %ff7rt_wr_a, 0.000000e+00\n"
      "  %ff7rt_wr_fallback = select i1 %ff7rt_wr_escape, float 0.000000e+00, float " +
      blend.ssr_a +
      "\n"
      "  %ff7rt_wr_confidence = select i1 %ff7rt_wr_hit, float 1.000000e+00, float %ff7rt_wr_fallback\n" +
      alpha;

  // Insert the WaterReflect ByteAddressBuffer load right before the earliest FMax line (after any PHIs in that block).
  const size_t insert_at = std::min({blend.fmax_line[0], blend.fmax_line[1], blend.fmax_line[2]});
  std::vector<std::string> load_ir = {
      "  %ff7rt_wr_h0 = call %dx.types.Handle @dx.op.createHandleFromBinding(i32 217, %dx.types.ResBind { i32 " +
          std::to_string(kReflectSrvRegister) + ", i32 " + std::to_string(kReflectSrvRegister) + ", i32 " +
          std::to_string(kReflectSrvSpace) + ", i8 0 }, i32 " + std::to_string(kReflectSrvRegister) + ", i1 false)",
      "  %ff7rt_wr_h = call %dx.types.Handle @dx.op.annotateHandle(i32 216, %dx.types.Handle %ff7rt_wr_h0, "
      "%dx.types.ResourceProperties { i32 11, i32 0 })",
      "  %ff7rt_wr_p0 = call %dx.types.ResRet.i32 @dx.op.rawBufferLoad.i32(i32 139, %dx.types.Handle %ff7rt_wr_h, "
      "i32 0, i32 undef, i8 7, i32 4)",
      "  %ff7rt_wr_pitch = extractvalue %dx.types.ResRet.i32 %ff7rt_wr_p0, 0",
      "  %ff7rt_wr_px = fptoui float " + sv_pos_x + " to i32",
      "  %ff7rt_wr_py = fptoui float " + sv_pos_y + " to i32",
      "  %ff7rt_wr_row = mul i32 %ff7rt_wr_pitch, %ff7rt_wr_py",
      "  %ff7rt_wr_idx = add i32 %ff7rt_wr_row, %ff7rt_wr_px",
      "  %ff7rt_wr_off0 = mul i32 %ff7rt_wr_idx, 16",
      "  %ff7rt_wr_off = add i32 %ff7rt_wr_off0, 16",
      "  %ff7rt_wr_v = call %dx.types.ResRet.i32 @dx.op.rawBufferLoad.i32(i32 139, %dx.types.Handle %ff7rt_wr_h, "
      "i32 %ff7rt_wr_off, i32 undef, i8 15, i32 4)",
      "  %ff7rt_wr_lo = extractvalue %dx.types.ResRet.i32 %ff7rt_wr_v, 0",
      "  %ff7rt_wr_hi = extractvalue %dx.types.ResRet.i32 %ff7rt_wr_v, 1",
      "  %ff7rt_wr_r_base = call float @dx.op.legacyF16ToF32(i32 131, i32 %ff7rt_wr_lo)",
      "  %ff7rt_wr_g0 = lshr i32 %ff7rt_wr_lo, 16",
      "  %ff7rt_wr_g_base = call float @dx.op.legacyF16ToF32(i32 131, i32 %ff7rt_wr_g0)",
      "  %ff7rt_wr_b_base = call float @dx.op.legacyF16ToF32(i32 131, i32 %ff7rt_wr_hi)",
      "  %ff7rt_wr_a0 = lshr i32 %ff7rt_wr_hi, 16",
      "  %ff7rt_wr_a = call float @dx.op.legacyF16ToF32(i32 131, i32 %ff7rt_wr_a0)",
      "  %ff7rt_wr_hit = fcmp ogt float %ff7rt_wr_a, 0.000000e+00",
  };
  if (!WaterDetail(ir, load_ir)) {
    // A shader variant without scene depth still gets its traced colour.
    for (std::string c : {"r", "g", "b"})
      load_ir.push_back("  %ff7rt_wr_" + c + " = fmul float %ff7rt_wr_" + c + "_base, 1.000000e+00");
  } else if (KnownWater(ir) && !ShoreColour(lines)) return Fail(why, "missing water RGB output");
  lines.insert(lines.begin() + static_cast<ptrdiff_t>(insert_at), load_ir.begin(), load_ir.end());

  if (!AddWaterReflectSrvMetadata(lines, why)) return false;

  text = Join(lines);
  return true;
}

}  // namespace

bool PatchPair(const ff7r::Dxc& dxc, const void* code, size_t size, std::vector<uint8_t>* gbuf,
               std::vector<uint8_t>* reflect, std::string* why) {
  std::string text;
  if (!dxc.Disassemble(code, size, &text, why)) return false;
  const Ir ir = Parse(text);
  return PatchGbufText(ir, text, why) && dxc.Assemble(text, gbuf, why) && PatchReflectText(ir, text, why) &&
         dxc.Assemble(text, reflect, why);
}

bool PatchGbuf(const ff7r::Dxc& dxc, const void* code, size_t size, std::vector<uint8_t>* patched, std::string* why) {
  std::string text;
  if (!dxc.Disassemble(code, size, &text, why)) return false;
  if (!PatchGbufText(Parse(text), text, why)) return false;
  return dxc.Assemble(text, patched, why);
}

bool PatchReflect(const ff7r::Dxc& dxc, const void* code, size_t size, std::vector<uint8_t>* patched,
                  std::string* why) {
  std::string text;
  if (!dxc.Disassemble(code, size, &text, why)) return false;
  if (!PatchReflectText(Parse(text), text, why)) return false;
  return dxc.Assemble(text, patched, why);
}

}  // namespace ff7rt::water_patch
