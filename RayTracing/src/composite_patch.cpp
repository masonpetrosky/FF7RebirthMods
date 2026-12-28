// SPDX-License-Identifier: MIT

#include "composite_patch.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <sstream>
#include <utility>

#include "dxil_names.hpp"
#include "fill_mark.h"

namespace ff7rt::composite {
namespace {

bool Fail(std::string* why, std::string what) {
  *why = std::move(what);
  return false;
}

// The disassembly as lines, each value's defining line and the lines that read it.
struct Ir {
  std::vector<std::string> lines;
  std::map<std::string, size_t> def;
  std::map<std::string, std::vector<size_t>> uses;
};

// The %-names on a line, in order (values and the dx.types type names alike).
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

// The value a line defines ("  %v = ..."), empty when none.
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

// A binary float instruction "%r = <op> [flags] float a, b": its operands, when line is one with that op.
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

// The lines that read `value` and are a binary `op` with `value` as operand `position` (0, 1); their defined values
// and their other operand.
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

// The lines reading `value` that contain `marker` (an operation's name), their defined values.
std::vector<size_t> UsesWith(const Ir& ir, const std::string& value, const char* marker) {
  std::vector<size_t> out;
  const auto it = ir.uses.find(value);
  if (it == ir.uses.end()) return out;
  for (const size_t i : it->second)
    if (ir.lines[i].find(marker) != std::string::npos) out.push_back(i);
  return out;
}

// A resource's binding from the disassembly's table ("; Name  Type  Format  Dim  ID  HLSL Bind  Count"): its class
// letter (t, u), register and space.
bool Bind(const Ir& ir, const std::string& name, char* letter, uint32_t* reg, uint32_t* space) {
  for (const std::string& line : ir.lines) {
    if (line.rfind("; ", 0) != 0) continue;
    std::istringstream in(line.substr(2));
    std::vector<std::string> words;
    for (std::string w; in >> w;) words.push_back(w);
    if (words.size() < 7 || words[0] != name) continue;
    const std::string& bind = words[words.size() - 2];  // "t14" or "t0,space5"
    *letter = bind[0];
    *reg = static_cast<uint32_t>(std::stoul(bind.substr(1)));
    const size_t s = bind.find(",space");
    *space = s == std::string::npos ? 0 : static_cast<uint32_t>(std::stoul(bind.substr(s + 6)));
    return true;
  }
  return false;
}

// A resource's handle (createHandleFromBinding) and every annotation of it.
bool Handles(const Ir& ir, const std::string& name, std::vector<std::string>* annotated, std::string* why) {
  char letter = 0;
  uint32_t reg = 0, space = 0;
  if (!Bind(ir, name, &letter, &reg, &space)) return Fail(why, name + " is not declared");
  const int cls = letter == 't' ? 0 : letter == 'u' ? 1 : -1;
  if (cls < 0) return Fail(why, name + " is neither an SRV nor a UAV");
  const std::string bind = reg == 0 && space == 0 && cls == 0
                               ? "%dx.types.ResBind zeroinitializer"
                               : "%dx.types.ResBind { i32 " + std::to_string(reg) + ", i32 " + std::to_string(reg) +
                                     ", i32 " + std::to_string(space) + ", i8 " + std::to_string(cls) + " }";
  std::string handle;
  for (const std::string& line : ir.lines)
    if (line.find("@dx.op.createHandleFromBinding(") != std::string::npos && line.find(bind) != std::string::npos)
      handle = Defined(line);
  if (handle.empty()) return Fail(why, name + "'s handle not found");
  for (const size_t i : UsesWith(ir, handle, "@dx.op.annotateHandle(")) annotated->push_back(Defined(ir.lines[i]));
  if (annotated->empty()) return Fail(why, name + "'s handle is never annotated");
  return true;
}

// The one textureLoad of a texture (by name) and the values of its first `needed` channels (AmbiguousLightB's alpha
// is never read).
bool LoadChannels(const Ir& ir, const std::string& name, int needed, std::string channels[4], std::string* why) {
  std::vector<std::string> annotated;
  if (!Handles(ir, name, &annotated, why)) return false;
  std::vector<std::string> loads;
  for (const std::string& h : annotated)
    for (const size_t i : UsesWith(ir, h, "@dx.op.textureLoad.f32(")) loads.push_back(Defined(ir.lines[i]));
  if (loads.size() != 1) return Fail(why, name + " is loaded " + std::to_string(loads.size()) + " times, not once");
  for (const size_t i : UsesWith(ir, loads[0], "extractvalue %dx.types.ResRet.f32 ")) {
    const std::string& line = ir.lines[i];
    const size_t comma = line.rfind(", ");
    const int c = comma == std::string::npos ? -1 : std::atoi(line.c_str() + comma + 2);
    if (c >= 0 && c < 4) channels[c] = Defined(line);
  }
  for (int c = 0; c < needed; ++c)
    if (channels[c].empty()) return Fail(why, name + "'s channel " + std::to_string(c) + " not found");
  return true;
}

// The one fmul that scales a loaded channel (by OneOverPreExposure, as the composite reads its textures).
bool Scaled(const Ir& ir, const std::string& channel, std::string* scaled, std::string* why) {
  const std::vector<Use> uses = BinaryUses(ir, channel, "fmul", 1);
  if (uses.size() != 1) return Fail(why, channel + " is scaled " + std::to_string(uses.size()) + " times, not once");
  *scaled = uses[0].defined;
  return true;
}

// What a select takes where its condition does not hold ("%r = select i1 %c, float a, float b"); empty for another
// line.
std::string Otherwise(const std::string& line) {
  if (line.find(" = select i1 ") == std::string::npos) return {};
  const size_t last = line.rfind(", float ");
  const size_t end = last == std::string::npos ? last : line.find_first_of(" ,", last + 8);
  return last == std::string::npos ? std::string()
                                   : line.substr(last + 8, end == std::string::npos ? end : end - last - 8);
}

// The material's AO in the AO and multi-bounce factor `factor` (a product: the shaped AO times the multi-bounce
// factor): the shaped AO an fadd with min(the AO texture's, the material's) among its operands; that min's second. For
// an eye the game takes the AO texture's squared there, and before it, for all it asks of the material's, 1: an eye has
// none painted. Our rays have seen the lids and the brow themselves, so ours is that 1 (until 2026-12-25 it was the
// square, and eyes had as little as half of the light round them).
bool MaterialAo(const Ir& ir, const std::string& factor, std::string* material, std::string* shaped_ao) {
  const auto f = ir.def.find(factor);
  std::string f0, f1;
  if (f == ir.def.end() || !Binary(ir.lines[f->second], "fmul", &f0, &f1)) return false;
  for (const std::string& shaped : {f0, f1}) {
    const auto s = ir.def.find(shaped);
    std::string s0, s1;
    if (s == ir.def.end() || !Binary(ir.lines[s->second], "fadd", &s0, &s1)) continue;
    for (const std::string& low : {s0, s1}) {
      const auto l = ir.def.find(low);
      if (l == ir.def.end()) continue;
      const std::string& line = ir.lines[l->second];
      const std::string call = "@dx.op.binary.f32(i32 36, float ";  // FMin(a, b)
      const size_t at = line.find(call);
      if (at == std::string::npos) continue;
      const size_t comma = line.find(", float ", at + call.size());
      const size_t end = line.find(')', comma);
      if (comma == std::string::npos || end == std::string::npos) continue;
      *material = line.substr(comma + 8, end - comma - 8);
      const auto chosen = ir.def.find(*material);
      const std::string others = chosen == ir.def.end() ? std::string() : Otherwise(ir.lines[chosen->second]);
      if (!others.empty()) *material = others;
      *shaped_ao = shaped;
      return !material->empty() && (*material)[0] == '%';
    }
  }
  return false;
}

// The one line reading `value` that contains `marker` (a dx.op call's name and opcode), its defined value; empty when
// not exactly one.
std::string OnlyUseWith(const Ir& ir, const std::string& value, const char* marker) {
  const std::vector<size_t> uses = UsesWith(ir, value, marker);
  return uses.size() == 1 ? Defined(ir.lines[uses[0]]) : std::string();
}

// `operand` replaced by `with` on a line where it stands as a whole operand (followed by ',', ')' or the line's end).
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

// `value` as it would come out with `with` in the place of `from`: the lines between the two once more, under names
// that begin with `prefix`, into `out`; its name. (No line above `from` can depend on it, so the walk ends there.)
std::string WithInstead(const Ir& ir, const std::string& value, const std::string& from, const std::string& with,
                        const std::string& prefix, std::vector<std::string>* out) {
  if (value == from) return with;
  const auto d = ir.def.find(value), first = ir.def.find(from);
  if (d == ir.def.end() || first == ir.def.end() || d->second <= first->second) return value;
  std::string line = ir.lines[d->second].substr(2 + value.size());
  bool other = false;
  for (const std::string& operand : Names(line)) {
    const std::string now = WithInstead(ir, operand, from, with, prefix, out);
    if (now != operand) other = ReplaceOperand(line, operand, now) || other;
  }
  if (!other) return value;
  const std::string name = prefix + "." + std::to_string(out->size());
  out->push_back("  " + name + line);
  return name;
}

// Stage 6's specular path (composite_patch.hpp): the edits, as lines inserted before lines, and operands replaced.
// An actual ray already tested visibility. Its light keeps material cavities and skips a second
// screen-space shadow. The game's room capture and AmbiguousLightA still need their full occlusion.
// Applying the ray's rule to all three erases contact shadows even with a tiny share of ray light.
bool PatchSpecular(const Ir& ir, const std::string& material_ao, std::vector<std::string>& lines,
                   std::map<size_t, std::vector<std::string>>& before, std::string* why) {
  std::string ssr[4], scaled[3], r[3], captures[3];
  if (!LoadChannels(ir, "ScreenSpaceReflectionsTexture", 4, ssr, why)) return false;
  size_t sum_line[3] = {}, occluded_line[3] = {};
  std::string occlusion;
  for (int c = 0; c < 3; ++c) {
    const std::string n = std::to_string(c);
    if (!Scaled(ir, ssr[c], &scaled[c], why)) return false;
    // The log-space blend: exp2(log2(max(1e-9, D)) + (log2(max(1e-9, SSR)) - log2(max(1e-9, D))) x SSR's alpha).
    const std::string high = OnlyUseWith(ir, scaled[c], "@dx.op.binary.f32(i32 35, ");               // FMax
    const std::string log = high.empty() ? "" : OnlyUseWith(ir, high, "@dx.op.unary.f32(i32 23, ");  // Log
    if (log.empty()) return Fail(why, "SSR's channel " + n + " is not taken to log2 once");
    const std::vector<Use> sub = BinaryUses(ir, log, "fsub", 0);
    if (sub.size() != 1) return Fail(why, "SSR's log2 of channel " + n + " is not the minuend of one fsub");
    // The captures' side: the fsub's subtrahend is Log(FMax(1e-9, D)); its argument is max(D, 1e-9).
    const auto captures_log = ir.def.find(sub[0].other);
    if (captures_log != ir.def.end()) {
      const std::string& line = ir.lines[captures_log->second];
      static const std::string kLog = "@dx.op.unary.f32(i32 23, float ";
      const size_t at = line.find(kLog);
      if (at != std::string::npos) {
        const size_t start = at + kLog.size(), end = line.find(')', start);
        if (end != std::string::npos) captures[c] = line.substr(start, end - start);
      }
    }
    if (captures[c].empty() || captures[c][0] != '%')
      return Fail(why, "the captures' side of the blend of channel " + n + " is not a Log of a value");
    const std::vector<Use> weighted = BinaryUses(ir, sub[0].defined, "fmul", 0);
    if (weighted.size() != 1 || weighted[0].other != ssr[3])
      return Fail(why, "the blend's difference of channel " + n + " is not weighted by SSR's alpha once");
    const std::vector<Use> added = BinaryUses(ir, weighted[0].defined, "fadd", 0);
    if (added.size() != 1) return Fail(why, "the blend's weighted difference of channel " + n + " is not added once");
    r[c] = OnlyUseWith(ir, added[0].defined, "@dx.op.unary.f32(i32 21, ");  // Exp
    if (r[c].empty()) return Fail(why, "the blend of channel " + n + " is not exp2'd once");
    // (AmbiguousLightA + R), then times the specular occlusion (the same in every channel).
    const std::vector<Use> sum = BinaryUses(ir, r[c], "fadd", 1);
    if (sum.size() != 1) return Fail(why, "R of channel " + n + " is not added to AmbiguousLightA once");
    const std::vector<Use> occluded = BinaryUses(ir, sum[0].defined, "fmul", 0);
    if (occluded.size() != 1) return Fail(why, "the specular sum of channel " + n + " is not occluded once");
    if (c == 0) occlusion = occluded[0].other;
    if (occluded[0].other != occlusion) return Fail(why, "the specular occlusion differs between channels");
    sum_line[c] = sum[0].line;
    occluded_line[c] = occluded[0].line;
  }
  // Keep the game's occluded sum. On a marked pixel, its reflection input is just the
  // capture times the share carried by alpha. Add the ray after the occlusion product.
  const size_t first_sum = std::min({sum_line[0], sum_line[1], sum_line[2]});
  before[first_sum].push_back("  %ff7rt.ssr = fcmp fast ogt float " + ssr[3] + ", 1.500000e+00");
  before[first_sum].push_back("  %ff7rt.sky = fadd fast float " + ssr[3] + ", -2.000000e+00");
  for (int c = 0; c < 3; ++c) {
    const std::string n = std::to_string(c), mine = "%ff7rt.r." + n;
    before[sum_line[c]].push_back("  %ff7rt.d." + n + " = fmul fast float %ff7rt.sky, " + captures[c]);
    before[sum_line[c]].push_back("  " + mine + " = select i1 %ff7rt.ssr, float %ff7rt.d." + n + ", float " + r[c]);
    if (!ReplaceOperand(lines[sum_line[c]], r[c], mine)) return Fail(why, "R's operand not found in its sum");
  }
  const size_t first_product = std::min({occluded_line[0], occluded_line[1], occluded_line[2]});
  before[first_product].push_back("  %ff7rt.mat_so = call float @dx.op.binary.f32(i32 35, float " + occlusion +
                                  ", float " + material_ao + ")");
  for (int c = 0; c < 3; ++c) {
    const std::string n = std::to_string(c);
    auto& line = lines[occluded_line[c]];
    const std::string product = Defined(line);
    if (product.empty()) return Fail(why, "the specular occlusion has no product");
    auto& insert = before[occluded_line[c]];
    insert.push_back("  %ff7rt.room." + n + line.substr(2 + product.size()));
    insert.push_back("  %ff7rt.ray." + n + " = fmul fast float " + scaled[c] + ", %ff7rt.mat_so");
    insert.push_back("  %ff7rt.both." + n + " = fadd fast float %ff7rt.room." + n + ", %ff7rt.ray." + n);
    line = "  " + product + " = select i1 %ff7rt.ssr, float %ff7rt.both." + n + ", float %ff7rt.room." + n;
  }
  return true;
}

// A float constant as the disassembly writes one that has no short decimal form: a double's bits.
std::string Literal(float value) {
  char text[24];
  snprintf(text, sizeof(text), "0x%016llX",
           static_cast<unsigned long long>(std::bit_cast<uint64_t>(static_cast<double>(value))));
  return text;
}

// The artists' part of the light on what we light, as the game shows it (composite_patch.hpp, kOurs). `b` and
// `b_scaled` are B's channels as loaded and in the composite's units; `steered` what the composite makes of B, and
// `dimmer` its m; `lit` our light with their part added, for the lines from `first_use` on.
bool PatchFill(const Ir& ir, const std::string b[4], const std::string b_scaled[3], const std::string steered[3],
               const std::string& dimmer, size_t first_use, std::vector<std::string>& lines,
               std::map<size_t, std::vector<std::string>>& before, std::string lit[3], std::string* why) {
  using namespace ff7rt::fill_mark;
  std::string a[4], a_scaled[3];
  if (!LoadChannels(ir, "EnvironmentIrradianceATexture", 3, a, why)) return false;
  size_t from = ir.def.at(b[3]), to = from;
  for (int c = 0; c < 3; ++c) {
    if (!Scaled(ir, a[c], &a_scaled[c], why)) return false;
    for (const std::string& value : {a_scaled[c], b_scaled[c]}) {
      from = std::min(from, ir.def.at(value));
      to = std::max(to, ir.def.at(value));
    }
  }
  for (size_t i = from; i <= to; ++i)
    if (ir.lines[i].find("<label>:") != std::string::npos || ir.lines[i].rfind("  br ", 0) == 0)
      return Fail(why, "the two irradiances are not loaded in one block");
  // Behind both: the bake's light as it was, by B's alpha and A's colour, where B is ours.
  const std::string exposure = BinaryUses(ir, b[0], "fmul", 1)[0].other;
  const std::string luma = "float " + Literal(0.2126f) + ", float " + Literal(0.7152f) + ", float " + Literal(0.0722f);
  constexpr int kNone = (127 + 1) << (23 - 13);  // the float 2 without a half's unused bits
  std::vector<std::string>& decode = before[to + 1];
  for (const std::string& line : {
           "ours = fcmp fast ogt float " + b[3] + ", 1.500000e+00",
           "bits = bitcast float " + b[3] + " to i32",
           std::string("code = lshr i32 %ff7rt.bits, 13"),
           "none = icmp eq i32 %ff7rt.code, " + std::to_string(kNone),
           "part.i = and i32 %ff7rt.code, " + std::to_string(kMarkParts - 1),
           "level.h = lshr i32 %ff7rt.code, " + std::to_string(std::countr_zero(kMarkParts)),
           "level.i = add i32 %ff7rt.level.h, " + std::to_string(-kNone / static_cast<int>(kMarkParts)),
           std::string("part.f = sitofp i32 %ff7rt.part.i to float"),
           std::string("level.f = sitofp i32 %ff7rt.level.i to float"),
           "part.s = fmul fast float %ff7rt.part.f, " + Literal(1 / kMarkPartSteps),
           "level.s = fmul fast float %ff7rt.level.f, " + Literal(1 / kMarkLevelSteps),
           "part.l = fadd fast float %ff7rt.part.s, " + Literal(-kMarkPartFloor),
           "level.l = fadd fast float %ff7rt.level.s, " + Literal(-kMarkLevelFloor),
           std::string("bake.l = fsub fast float %ff7rt.level.l, %ff7rt.part.l"),
           std::string("bake.e = call float @dx.op.unary.f32(i32 21, float %ff7rt.bake.l)"),  // Exp
           "bake = fmul fast float %ff7rt.bake.e, " + exposure,
           std::string("part.e = call float @dx.op.unary.f32(i32 21, float %ff7rt.part.l)"),
           std::string("part = select i1 %ff7rt.none, float 0.000000e+00, float %ff7rt.part.e"),
           "a = call float @dx.op.dot3.f32(i32 55, float " + a_scaled[0] + ", float " + a_scaled[1] + ", float " +
               a_scaled[2] + ", " + luma + ")",
           std::string("a.lit = fcmp fast ogt float %ff7rt.a, 0.000000e+00"),
           std::string("a.by = fdiv fast float %ff7rt.bake, %ff7rt.a"),
       })
    decode.push_back("  %ff7rt." + line);
  for (int c = 0; c < 3; ++c) {
    const std::string n = std::to_string(c), was = "%ff7rt.was." + n;
    // (Grey where A has no light, which goes by its own direction.)
    decode.push_back("  %ff7rt.a." + n + " = fmul fast float " + a_scaled[c] + ", %ff7rt.a.by");
    decode.push_back("  %ff7rt.back." + n + " = select i1 %ff7rt.a.lit, float %ff7rt.a." + n + ", float %ff7rt.bake");
    decode.push_back("  " + was + " = select i1 %ff7rt.ours, float %ff7rt.back." + n + ", float " + b_scaled[c]);
    // The steering reads B twice: for its luminance and for its colour.
    const auto uses = ir.uses.find(b_scaled[c]);
    if (uses == ir.uses.end() || uses->second.size() != 2)
      return Fail(why, "B's channel " + n + " is not read twice by the steering");
    for (const size_t i : uses->second)
      if (i <= to || i >= first_use || !ReplaceOperand(lines[i], b_scaled[c], was))
        return Fail(why, "B's channel " + n + " is read elsewhere than in the steering");
  }
  // Their part, whole; where m is under 1 only as much of it as ours falls short of it by.
  std::vector<std::string>& add = before[first_use];
  for (int c = 0; c < 3; ++c)
    add.push_back("  %ff7rt.theirs." + std::to_string(c) + " = fmul fast float " + steered[c] + ", %ff7rt.part");
  const auto luminance = [&](const std::string& r, const std::string& g, const std::string& blue) {
    return "call float @dx.op.dot3.f32(i32 55, float " + r + ", float " + g + ", float " + blue + ", " + luma + ")";
  };
  for (const std::string& line : {
           "own.l = " + luminance(b_scaled[0], b_scaled[1], b_scaled[2]),
           "theirs.l = " + luminance("%ff7rt.theirs.0", "%ff7rt.theirs.1", "%ff7rt.theirs.2"),
           std::string("short.l = fsub fast float %ff7rt.theirs.l, %ff7rt.own.l"),
           std::string("short.is = fcmp fast ogt float %ff7rt.short.l, 0.000000e+00"),
           std::string("short.by = fdiv fast float %ff7rt.short.l, %ff7rt.theirs.l"),
           std::string("short = select i1 %ff7rt.short.is, float %ff7rt.short.by, float 0.000000e+00"),
           "dimmed = fcmp fast olt float " + dimmer + ", 1.000000e+00",
           std::string("add = select i1 %ff7rt.dimmed, float %ff7rt.short, float 1.000000e+00"),
       })
    add.push_back("  %ff7rt." + line);
  for (int c = 0; c < 3; ++c) {
    const std::string n = std::to_string(c);
    lit[c] = "%ff7rt.lit." + n;
    add.push_back("  %ff7rt.added." + n + " = fmul fast float %ff7rt.theirs." + n + ", %ff7rt.add");
    add.push_back("  " + lit[c] + " = fadd fast float " + b_scaled[c] + ", %ff7rt.added." + n);
  }
  return true;
}

std::string Join(const std::vector<std::string>& lines) {
  std::string out;
  for (const std::string& l : lines) out += l + "\n";
  return out;
}

}  // namespace

bool IsComposite(const void* code, size_t size) {
  for (const char* name : {"EnvironmentIrradianceBTexture", "AmbiguousLightBTexture", "AmbientOcclusionTexture",
                           "OutTextureColor", "PrecomputedLightProbeSRVs"})
    if (!ContainsName(code, size, name)) return false;
  return true;
}

bool PatchText(std::string& text, Mode mode, std::string* why, bool reflections) {
  const Ir ir = Parse(text);
  // B: its colour scaled to the composite's units, and its alpha (our mark).
  std::string b[4], b_scaled[3], amb[4];
  if (!LoadChannels(ir, "EnvironmentIrradianceBTexture", 4, b, why) ||
      !LoadChannels(ir, "AmbiguousLightBTexture", 3, amb, why))
    return false;
  for (int c = 0; c < 3; ++c)
    if (!Scaled(ir, b[c], &b_scaled[c], why)) return false;
  // Per channel: sum = AmbiguousLightB (scaled) + m D_B, product = (AO x multi-bounce) x sum, diffuse = product x the
  // shading model's factor. The AO is the shaped one: lo + (1 - (1 - lo + a m)^5)^5 (a m - lo), lo = min(a, material
  // AO), the same in every channel; the material's AO (min's second operand) is what ours keeps, by the same factor.
  std::string m, product[3], summed[3], material_ao, shaped_ao, factors[3], amb_scaled[3], probe_light[3];
  size_t diffuse_line[3] = {};
  for (int c = 0; c < 3; ++c) {
    if (!Scaled(ir, amb[c], &amb_scaled[c], why)) return false;
    const std::vector<Use> sum = BinaryUses(ir, amb_scaled[c], "fadd", 0);
    if (sum.size() != 1) return Fail(why, "AmbiguousLightB's channel " + std::to_string(c) + " is not added once");
    // m D_B: m the same in every channel.
    const auto d = ir.def.find(sum[0].other);
    std::string m_here, light;
    if (d == ir.def.end() || !Binary(ir.lines[d->second], "fmul", &m_here, &light))
      return Fail(why, "the probe light of channel " + std::to_string(c) + " is not m times it");
    if (c == 0) m = m_here;
    if (m_here != m) return Fail(why, "the light modifier differs between channels");
    probe_light[c] = light;
    summed[c] = sum[0].defined;
    const std::vector<Use> times = BinaryUses(ir, sum[0].defined, "fmul", 1);
    if (times.size() != 1) return Fail(why, "the sum of channel " + std::to_string(c) + " is not multiplied once");
    product[c] = times[0].defined;
    factors[c] = times[0].other;  // the shaped AO x the multi-bounce factor
    std::string here, shaped;
    if (!MaterialAo(ir, times[0].other, &here, &shaped))
      return Fail(why, "the material's AO of channel " + std::to_string(c) + " not found (the shaped AO's min)");
    if (c == 0) material_ao = here, shaped_ao = shaped;
    if (here != material_ao || shaped != shaped_ao) return Fail(why, "the material's AO differs between channels");
    const std::vector<Use> factor = BinaryUses(ir, product[c], "fmul", 0);
    if (factor.size() != 1)
      return Fail(why, "the product of channel " + std::to_string(c) + " is not multiplied once by its factor");
    diffuse_line[c] = factor[0].line;
  }
  if (diffuse_line[1] != diffuse_line[0] + 3 || diffuse_line[2] != diffuse_line[1] + 3)
    return Fail(why, "the diffuse channels are not where they were (three lines apart)");

  std::vector<std::string> lines = ir.lines;
  std::map<size_t, std::vector<std::string>> before;  // lines inserted before a line
  if (mode == Mode::kOurs || mode == Mode::kProbes) {
    // Our mark is on our irradiance, its visibility traced (or the debug probe output). m has no part in it: with m the
    // artists dim the probes' daylight on the cast inside a moving set (to a twentieth in Chapter 12's cabin), whose
    // walls our rays have met. AmbiguousLightB, a light of the game's own, stays as it was.
    std::string lit[3];
    if (mode == Mode::kOurs) {
      if (!PatchFill(ir, b, b_scaled, probe_light, m, diffuse_line[0], lines, before, lit, why)) return false;
    } else {
      before[diffuse_line[0]].push_back("  %ff7rt.ours = fcmp fast ogt float " + b[3] + ", 1.500000e+00");
    }
    for (int c = 0; c < 3; ++c) {
      const std::string n = std::to_string(c);
      const std::string irr = "%ff7rt.irr." + n, kept = "%ff7rt.kept." + n, diffuse = "%ff7rt.diffuse." + n;
      if (mode == Mode::kOurs) {
        const std::string own = "%ff7rt.amb." + n;
        // The painted shade as the game has it where its screen-space AO is open (the shaped AO is then the
        // material's): with the light that bounces about within it, which for skin and light hair is up to half of it
        // and warm.
        std::vector<std::string> shade;
        const std::string painted = WithInstead(ir, factors[c], shaped_ao, material_ao, "%ff7rt.shade." + n, &shade);
        if (painted == factors[c] || shade.size() > 8)
          return Fail(why, "the bounce within the material's AO of channel " + n + " is not computed as it was");
        for (std::string& line : shade) before[diffuse_line[c]].push_back(std::move(line));
        before[diffuse_line[c]].push_back("  " + irr + " = fmul fast float " + lit[c] + ", " + painted);
        before[diffuse_line[c]].push_back("  " + own + " = fmul fast float " + factors[c] + ", " + amb_scaled[c]);
        before[diffuse_line[c]].push_back("  " + kept + " = fadd fast float " + irr + ", " + own);
      } else {
        // The game's own sum and factor with B for D_B.
        const std::string sum = "%ff7rt.sum." + n;
        before[diffuse_line[c]].push_back("  " + irr + " = fmul fast float " + m + ", " + b_scaled[c]);
        before[diffuse_line[c]].push_back("  " + sum + " = fadd fast float " + amb_scaled[c] + ", " + irr);
        before[diffuse_line[c]].push_back("  " + kept + " = fmul fast float " + factors[c] + ", " + sum);
      }
      before[diffuse_line[c]].push_back("  " + diffuse + " = select i1 %ff7rt.ours, float " + kept + ", float " +
                                        product[c]);
      std::string& line = lines[diffuse_line[c]];
      const size_t at = line.find(" float " + product[c] + ",");
      if (at == std::string::npos) return Fail(why, "the diffuse line's operand not found");
      line.replace(at + 7, product[c].size(), diffuse);
    }
    if (reflections && !PatchSpecular(ir, material_ao, lines, before, why)) return false;
  } else {
    // The sum of diffuse and specular, then pre-exposed into the output: the product (or the sum before its AO and
    // multi-bounce factor) alone instead.
    for (int c = 0; c < 3; ++c) {
      const std::string diffuse = Defined(ir.lines[diffuse_line[c]]);
      const std::vector<Use> sum = BinaryUses(ir, diffuse, "fadd", 0);
      if (sum.size() != 1) return Fail(why, "the diffuse of channel " + std::to_string(c) + " is not added once");
      std::string& line = lines[sum[0].line];
      const std::string& value = mode == Mode::kDebugSum          ? summed[c]
                                 : mode == Mode::kDebugMaterialAo ? material_ao
                                 : mode == Mode::kDebugProbeLight ? probe_light[c]
                                                                  : product[c];
      line = "  " + sum[0].defined + " = fadd fast float " + value + ", 0.000000e+00";
    }
    // The output's last store: its value, not added to what the output held, and alpha 1.
    std::vector<std::string> annotated;
    if (!Handles(ir, "OutTextureColor", &annotated, why)) return false;
    size_t store = 0;
    for (const std::string& h : annotated)
      for (const size_t i : UsesWith(ir, h, "@dx.op.textureStore.f32(")) store = std::max(store, i);
    if (store == 0) return Fail(why, "the output is never stored");
    std::string& line = lines[store];
    const size_t first = line.find("i32 undef, float ");
    const size_t last = line.find(", i8 15)");
    if (first == std::string::npos || last == std::string::npos) return Fail(why, "the store's shape is not known");
    std::istringstream values(line.substr(first + 11, last - first - 11));
    std::string replaced;
    for (int c = 0; c < 4; ++c) {
      std::string word, value;
      values >> word >> value;  // "float" "%v,"
      if (!value.empty() && value.back() == ',') value.pop_back();
      std::string loaded, added;
      const auto d = ir.def.find(value);
      if (word != "float" || d == ir.def.end() || !Binary(ir.lines[d->second], "fadd", &loaded, &added))
        return Fail(why, "the stored value " + std::to_string(c) + " is not the output plus the composite's");
      replaced += (c == 0 ? "float " : ", float ") + (c == 3 ? std::string("1.000000e+00") : added);
    }
    line.replace(first + 11, last - first - 11, replaced);
  }
  std::vector<std::string> out;
  out.reserve(lines.size() + 8);
  for (size_t i = 0; i < lines.size(); ++i) {
    const auto it = before.find(i);
    if (it != before.end()) out.insert(out.end(), it->second.begin(), it->second.end());
    out.push_back(std::move(lines[i]));
  }
  text = Join(out);
  return true;
}

bool Patch(const ff7r::Dxc& dxc, const void* code, size_t size, Mode mode, std::vector<uint8_t>* patched,
           std::string* why, bool reflections) {
  std::string text;
  if (!dxc.Disassemble(code, size, &text, why)) return false;
  if (!PatchText(text, mode, why, reflections)) return false;
  return dxc.Assemble(text, patched, why);
}

}  // namespace ff7rt::composite
