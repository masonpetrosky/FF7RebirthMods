"""Print a trial water_patch.cpp for the shared Costa and river material.

Historical experiment from aada8bb. Run against the unmodified source. Use the result only in a test build.
DXC SSA numbers below belong to one shader digest. The view buffer is %32,
GameTime is byte 2760, %115 and %116 are absolute XY, and the dot at %531
measures the squared length of the world normal before normalization.
Both clones need the same slopes for highlights and traced rays to agree.
"""

import math
import struct
from pathlib import Path


def scalar(value):
    rounded = struct.unpack("f", struct.pack("f", value))[0]
    return "0x" + struct.pack(">d", rounded).hex().upper()


def waves():
    lines = []

    def emit(expr):
        name = f"%swell{len(lines)}"
        lines.append(f"  {name} = {expr}")
        return name

    def op(kind, a, b):
        return emit(f"f{kind} fast float {a}, {b}")

    def unary(code, a):
        return emit(f"call float @dx.op.unary.f32(i32 {code}, float {a})")

    def scale(a, factor):
        return op("mul", a, scalar(factor))

    clock = emit("call %dx.types.CBufRet.f32 @dx.op.cbufferLoadLegacy.f32(i32 59, %dx.types.Handle %32, i32 172)")
    time = emit(f"extractvalue %dx.types.CBufRet.f32 {clock}, 2")
    nx, ny = "%524", "%527"
    # World XY in cm, deep-water dispersion. Sum slopes before the material normalizes.
    # Damp unresolved wavelengths as the projected footprint approaches half a cycle.
    for i, angle in enumerate([12, 61, -21, 32, 83, -38, 47, 5, 102, -12, 67, 23]):
        k = math.tau / (2450 * 0.758**i)
        x, y = math.cos(math.radians(angle)), math.sin(math.radians(angle))
        spatial = op("add", scale("%115", k * x), scale("%116", k * y))
        phase = op("sub", spatial, scale(time, math.sqrt(981 * k)))
        width = op("add", unary(6, unary(83, spatial)), unary(6, unary(84, spatial)))
        weight = unary(7, op("sub", scalar(1.5), scale(width, 1.5 / math.pi)))
        slope = scale(op("mul", weight, unary(12, phase)), 0.012)
        nx = op("sub", nx, scale(slope, x))
        ny = op("sub", ny, scale(slope, y))
    return "\n".join(lines) + "\n", nx, ny


def trial(source):
    marker = "  %531 = call float @dx.op.dot3.f32"
    code, x, y = waves()
    hook = f"""
  if (text.find("shader hash: be5a6f09d4d8abae8e91817af59fd6d9") != std::string::npos) {{
    const auto at = text.find("{marker}");
    if (at == std::string::npos) return {{}};
    std::string trial = text;
    for (const auto& [a,b] : std::map<std::string,std::string>{{{{"%524","{x}"}},{{"%527","{y}"}}}}) {{
      for (auto i = at; (i = trial.find(a,i)) != std::string::npos; i += b.size())
        if (!std::isdigit(static_cast<unsigned char>(trial[i+a.size()]))) trial.replace(i,a.size(),b);
    }}
    trial.insert(at, R"wave({code})wave");
    return ParseOriginal(trial);
  }}
  return ParseOriginal(text);
"""
    original = "Ir Parse(const std::string& text) {"
    if source.count(original) != 1:
        raise ValueError("Expected the water patch from aada8bb with one matching shader block")
    return source.replace(
        original,
        "Ir ParseOriginal(const std::string& text);\n"
        + original
        + hook
        + "}\nIr ParseOriginal(const std::string& text) {",
    )


if __name__ == "__main__":
    root = Path(__file__).resolve().parents[3]
    print(trial((root / "RayTracing/src/water/water_patch.cpp").read_text()), end="")
