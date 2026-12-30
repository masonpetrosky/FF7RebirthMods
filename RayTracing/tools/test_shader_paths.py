"""Exercise current shader paths and old experiment specs without requiring DXC."""

import tempfile
import unittest
from pathlib import Path

import shader_variants as variants


class ShaderPaths(unittest.TestCase):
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

    def test_recipes(self):
        recipes = variants.recipes()
        self.assertTrue(set(variants.PASSES).issubset(recipes))
        for name, (file, *_rest) in recipes.items():
            self.assertTrue((variants.ROOT / "src" / file).is_file(), name)


if __name__ == "__main__":
    unittest.main()
