"""Exercise current shader paths and old experiment specs without requiring DXC."""

import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

import check_shaders
import shader_variants as variants


class ShaderPaths(unittest.TestCase):
    def test_incomplete_shader(self):
        with tempfile.TemporaryDirectory() as tmp:
            header = Path(tmp) / "kIncomplete.h"
            for count in (0, 1, 0xFFFFFFFF):
                shell = b"DXBC" + bytes(20) + (36).to_bytes(4, "little") + count.to_bytes(4, "little") + bytes(4)
                data = ",".join(f"0x{x:02x}" for x in shell)
                header.write_text(
                    "#if 0\ndefine void @main() {}\n#endif\nconst unsigned char kIncomplete[] = {" + data + "};",
                    encoding="ascii",
                )
                with self.assertRaisesRegex(ValueError, "invalid DXIL"):
                    check_shaders.analyze_header(header)

    def test_edit_copy(self):
        original = variants.ROOT / "src/indirect/path_indirect.hlsl"
        before = original.read_bytes()
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp) / "src"
            variants.copy_with([("path_indirect.hlsl", before.decode("utf-8").splitlines()[0], "// edited")], folder)
            path = variants.edit_path(folder, "indirect/path_indirect.hlsl")
            self.assertTrue(path.read_text("utf-8").startswith("// edited"))
            self.assertEqual(original.read_bytes(), before)
            (folder / "direct/path_indirect.hlsl").touch()
            for name in ("path_indirect.hlsl", "missing.hlsl", "../outside.hlsl", original):
                with self.subTest(name=name), self.assertRaises(SystemExit):
                    variants.edit_path(folder, name)
            self.assertEqual(variants.edit_path(folder, path.relative_to(folder)), path)

    def test_legacy_probe_edit(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp) / "src"
            variants.copy_with([("probes_common.hlsli", "kAfreshUpdates = 4", "kAfreshUpdates = 8")], folder)
            self.assertIn("kAfreshUpdates = 8", (folder / "indirect/probe_diagnostics.hlsli").read_text("utf-8"))

    def test_legacy_kernel_edit(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp) / "src"
            variants.copy_with(
                [("probes.hlsl", "groupshared float4 g_rays", "/* edit */ groupshared float4 g_rays")], folder
            )
            self.assertIn("/* edit */", (folder / "indirect/probes_blend.hlsli").read_text("utf-8"))

    def test_dxc_reconfiguration(self):
        cmake = shutil.which("cmake")
        cache = variants.ROOT.parent / "build/CMakeCache.txt"
        if not cmake and cache.is_file():
            cmake = next(
                (l.split("=", 1)[1] for l in cache.read_text().splitlines() if l.startswith("CMAKE_COMMAND:")), None
            )
        if not cmake:
            self.skipTest("CMake unavailable")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build = root / "build"
            select = variants.ROOT / "cmake/select_dxc.cmake"
            (root / "CMakeLists.txt").write_text(
                f'cmake_minimum_required(VERSION 3.24)\nproject(selection NONE)\ninclude("{select.as_posix()}")\n'
            )
            for folder in ("first", "second release"):
                location = root / folder
                location.mkdir()
                exe = location / ("dxc.exe" if os.name == "nt" else "dxc")
                exe.touch()
                exe.chmod(0o755)
                subprocess.run([cmake, "-S", root, "-B", build, f"-DDXC_DIR={location.as_posix()}"], check=True)
                self.assertIn(f"DXC_EXE:FILEPATH={exe.as_posix()}", (build / "CMakeCache.txt").read_text())

    def test_recipes(self):
        recipes = variants.recipes()
        self.assertTrue(set(variants.PASSES).issubset(recipes))
        for name, (file, *_rest) in recipes.items():
            self.assertTrue((variants.ROOT / "src" / file).is_file(), name)


if __name__ == "__main__":
    unittest.main()
