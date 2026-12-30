"""Upscales selected game textures and packs them into a ~mods container."""

from __future__ import annotations

import hashlib
import subprocess
import tempfile
import time
from dataclasses import dataclass
from pathlib import Path

import numpy as np

from . import dds, iostore_writer, mip_cache
from .cityhash import ue_hash
from .game import Game, TexturePackage, file_path_from_package
from .iostore import BULK_DATA, EXPORT_BUNDLE_DATA, chunk_id
from .pack_name import validate_pack_name
from .resize import ResizedTexture, add_top_mips
from .texture import mip_size as texture_mip_size

ROOT = Path(__file__).resolve().parents[1]
TEXCONV = ROOT / "bin" / "texconv.exe"
REPAK = ROOT / "bin" / "repak.exe"

# Formats the pipeline re-encodes, and the DXGI format texconv should produce for each.
ENCODE = {"PF_DXT1": "BC1_UNORM", "PF_BC7": "BC7_UNORM", "PF_BC5": "BC5_UNORM"}
NORMAL_FORMATS = {"PF_BC5"}  # two-channel tangent-space normal maps (X, Y; Z is reconstructed)
R8G8B8A8_UNORM = 28


def _texconv(args: list[str]) -> None:
    subprocess.run([str(TEXCONV), "-nologo", "-y", "-dx10", *args], check=True, capture_output=True)


def decode_mip(tp: TexturePackage, index: int, tmp: Path) -> np.ndarray:
    """Decodes one mip to an HxWx4 uint8 array (raw values, no color-space conversion)."""
    mip = tp.texture.mips[index]
    src = tmp / "src.dds"
    dds.write(src, mip.width, mip.height, dds.dxgi_format(tp.texture.pixel_format, False), [tp.mip_data(index)])
    _texconv(["-f", "R8G8B8A8_UNORM", "-m", "1", "-sx", "_rgba", "-o", str(tmp), str(src)])
    width, height, _fmt, mips = dds.read(tmp / "src_rgba.dds")
    return np.frombuffer(mips[0], dtype=np.uint8).reshape(height, width, 4)


def encode_mip(rgba: np.ndarray, pixel_format: str, tmp: Path) -> bytes:
    height, width, _ = rgba.shape
    src = tmp / "up.dds"
    dds.write(src, width, height, R8G8B8A8_UNORM, [np.ascontiguousarray(rgba, dtype=np.uint8).tobytes()])
    _texconv(["-f", ENCODE[pixel_format], "-m", "1", "-sx", "_bc", "-o", str(tmp), str(src)])
    return dds.read(tmp / "up_bc.dds")[3][0]


_probe_blocks: dict[str, tuple[bytes, bytes]] = {}


def probe_payload(pixel_format: str, width: int, height: int, square: int = 64) -> bytes:
    """A black/white checkerboard with `square`-texel squares, encoded in the texture's block format.

    Used in place of the upscaled top mip to check in game that the added mip is actually displayed:
    surfaces near the camera turn into a checkerboard and look normal again farther away."""
    if pixel_format not in _probe_blocks:
        white = np.full((4, 4, 4), 255, dtype=np.uint8)
        black = np.zeros((4, 4, 4), dtype=np.uint8)
        black[..., 3] = 255
        with tempfile.TemporaryDirectory() as tmp_name:
            _probe_blocks[pixel_format] = (
                encode_mip(white, pixel_format, Path(tmp_name)),
                encode_mip(black, pixel_format, Path(tmp_name)),
            )
    white_block, black_block = _probe_blocks[pixel_format]
    blocks_x, blocks_y, per_square = (width + 3) // 4, (height + 3) // 4, square // 4
    rows = [
        b"".join(white_block if (bx // per_square + parity) % 2 == 0 else black_block for bx in range(blocks_x))
        for parity in (0, 1)
    ]
    return b"".join(rows[(by // per_square) % 2] for by in range(blocks_y))


@dataclass
class Result:
    package_path: str
    status: str  # "upscaled", "cached", "skipped: ...", "failed: ..."
    seconds: float = 0.0


class Pipeline:
    def __init__(
        self,
        game: Game,
        model_path: str,
        work_dir: Path,
        srgb: bool = True,
        cached_only: bool = False,
        color_fix: bool = True,
        fallback_cache: Path | None = None,
        probe: bool = False,
    ):
        self.game = game
        self.cached_only = cached_only
        self.probe = probe
        self.model_path = model_path
        self.model_id = mip_cache.model_id(Path(model_path))
        self.work_dir = Path(work_dir)
        self.srgb = srgb
        self.color_fix = color_fix
        # Results made with other settings (e.g. before an upgrade) to reuse where these settings have none.
        self.fallback_cache = Path(fallback_cache) if fallback_cache else None
        self._upscaler = None

    @property
    def upscaler(self):
        if self._upscaler is None:
            from .upscale import Upscaler  # imports torch lazily

            self._upscaler = Upscaler(self.model_path, bf16=True)
        return self._upscaler

    def _cache_path(self, tp: TexturePackage, factor: int = 2) -> Path:
        digest = hashlib.sha1(tp.mip_data(0)).hexdigest()[:16]
        normal = tp.texture.pixel_format in NORMAL_FORMATS
        variant = mip_cache.variant(self.model_id, self.srgb, self.color_fix, normal)
        tex = tp.texture
        level = "" if factor == 2 else f"_x{factor}"
        name = f"{tp.package_path.rsplit('/', 1)[1]}_{digest}{level}.bin"
        return self.work_dir / "cache" / variant / f"{tex.pixel_format}-{tex.width}x{tex.height}-{name}"

    def process(self, package_path: str, factor: int = 2) -> tuple[Result, ResizedTexture | None]:
        """Add one top mip at 2x, or two at 4x and 2x."""
        if factor not in (2, 4):
            raise ValueError(f"Expected factor 2 or 4 for {package_path}, got {factor!r}")
        start = time.time()
        tp = self.game.load_texture(package_path)
        tex = tp.texture
        if tex.pixel_format not in ENCODE:
            return Result(package_path, f"skipped: format {tex.pixel_format}"), None
        if tex.mips[0].location != "bulk":
            return Result(package_path, "skipped: top mip not in bulk data"), None
        factors = [f for f in (4, 2) if f <= factor]
        sizes = [(tex.width * f, tex.height * f) for f in factors]
        cache = self._cache_path(tp, factor)
        expected = sum(texture_mip_size(tex.pixel_format, w, h) for w, h in sizes)
        blob = mip_cache.read_entry(cache, expected)
        if blob is None and self.fallback_cache:
            blob = mip_cache.read_entry(self.fallback_cache / cache.name, expected)
            if blob is None:
                # Legacy names lack format and dimensions. Only trust a user-selected fallback.
                blob = mip_cache.read_entry(self.fallback_cache / cache.name.split("-", 2)[2], expected)
        if blob is not None:
            mips, pos = [], 0
            for w, h in sizes:
                n = texture_mip_size(tex.pixel_format, w, h)
                data = probe_payload(tex.pixel_format, w, h) if self.probe else blob[pos : pos + n]
                mips.append((data, w, h))
                pos += n
            return Result(package_path, "cached", time.time() - start), add_top_mips(tp, mips)
        if self.cached_only:
            return Result(package_path, "skipped: not upscaled yet"), None

        with tempfile.TemporaryDirectory() as tmp_name:
            tmp = Path(tmp_name)
            rgba = decode_mip(tp, 0, tmp)
            if tex.pixel_format in NORMAL_FORMATS:
                xy = rgba[..., :2].astype(np.float32) / 255.0 * 2.0 - 1.0
                if xy.std(axis=(0, 1)).max() < 1.0 / 255.0:
                    return Result(package_path, "skipped: flat"), None
                images = []
                for level in self.upscaler.upscale_normals(xy, factors):
                    out = np.zeros((*level.shape[:2], 4), dtype=np.uint8)
                    out[..., :2] = np.clip((level + 1.0) * 0.5 * 255.0 + 0.5, 0, 255).astype(np.uint8)
                    out[..., 3] = 255
                    images.append(out)
            else:
                if rgba[..., :3].std(axis=(0, 1)).max() < 1.0:
                    return Result(package_path, "skipped: flat"), None
                rgb = rgba[..., :3].astype(np.float32) / 255.0
                # Transparent texels hold no real colour (BC1 stores them black), so they don't steer the colour fix.
                weight = rgba[..., 3].astype(np.float32) / 255.0 if rgba[..., 3].min() < 255 else None
                levels = self.upscaler.upscale_levels(
                    rgb, factors, wrap=True, srgb=self.srgb, match=self.color_fix, mask=weight
                )
                images = []
                for level, (w, h) in zip(levels, sizes):
                    out = np.empty((h, w, 4), dtype=np.uint8)
                    out[..., :3] = np.clip(level * 255.0 + 0.5, 0, 255).astype(np.uint8)
                    if rgba[..., 3].min() < 255:
                        from PIL import Image

                        out[..., 3] = np.asarray(Image.fromarray(rgba[..., 3]).resize((w, h), Image.Resampling.LANCZOS))
                    else:
                        out[..., 3] = 255
                    images.append(out)
            payloads = [encode_mip(image, tex.pixel_format, tmp) for image in images]
        mip_cache.write_entry(cache, b"".join(payloads), expected)
        if self.probe:
            payloads = [probe_payload(tex.pixel_format, w, h) for w, h in sizes]
        mips = [(data, w, h) for data, (w, h) in zip(payloads, sizes)]
        return Result(package_path, "upscaled", time.time() - start), add_top_mips(tp, mips)


def write_mod(out_dir: Path, mod_name: str, items) -> Path:
    """items: iterable of (package path, ResizedTexture); consumed lazily so memory stays flat."""
    validate_pack_name(mod_name)
    container_id = ue_hash(mod_name)
    entries = {}

    def chunks():
        for package_path, r in items:
            package_id = ue_hash(package_path)
            if package_id in entries:
                raise ValueError(f"Duplicate package ID for {package_path}")
            entries[package_id] = r.store_entry
            relative = file_path_from_package(package_path)
            yield chunk_id(package_id, EXPORT_BUNDLE_DATA), r.package, relative + ".uasset"
            yield chunk_id(package_id, BULK_DATA), r.bulk, relative + ".ubulk"
        yield (
            iostore_writer.container_header_chunk_id(container_id),
            iostore_writer.build_container_header(container_id, entries),
            None,
        )

    out_dir.mkdir(parents=True, exist_ok=True)
    utoc = out_dir / f"{mod_name}.utoc"
    iostore_writer.write_container(utoc, container_id, chunks(), repak=REPAK)
    return utoc
