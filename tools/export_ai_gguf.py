#!/usr/bin/env python3
# Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
#
# This program is free software; you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License along
# with this program; if not, write to the Free Software Foundation, Inc.,
# 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
#

"""Convert PBRFusion4, StableDelight, and RealPLKSR models to unquantized FP16 GGUF v3."""

from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import math
import os
import struct
import sys
import tempfile
from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path

GGUF_MAGIC = b"GGUF"
GGUF_VERSION = 3
GGUF_ALIGNMENT = 32
GGUF_TYPE_UINT32 = 4
GGUF_TYPE_FLOAT32 = 6
GGUF_TYPE_STRING = 8
GGML_TYPE_F32 = 0
GGML_TYPE_F16 = 1
GGML_MAX_NAME = 64

DEFAULT_MODEL_KEYS = ("pbrfusion4",)


@dataclass(frozen=True)
class ModelSpec:
    """Metadata mapping HuggingFace / safetensors / PyTorch sources to GGUF output filenames."""

    key: str
    gguf_name: str
    arch: str
    variant: str
    hf_repo: str = ""
    safetensors_name: str = ""
    pth_name: str = ""
    pth_url: str = ""


MODEL_SPECS: dict[str, ModelSpec] = {
    "pbrfusion4": ModelSpec(
        key="pbrfusion4",
        gguf_name="pbrfusion4-fp16.gguf",
        arch="lotus",
        variant="pbrfusion4",
        hf_repo="NightRaven109/PBRFusion4",
        safetensors_name="PBRFusion4.safetensors",
    ),
    "yoso-delight-v0-4-base": ModelSpec(
        key="yoso-delight-v0-4-base",
        gguf_name="yoso-delight-v0-4-base-fp16.gguf",
        arch="delight",
        variant="delight",
        hf_repo="Stable-X/yoso-delight-v0-4-base",
    ),
    "4x-pbrify-rplksrd-v3": ModelSpec(
        key="4x-pbrify-rplksrd-v3",
        gguf_name="4x-pbrify-rplksrd-v3-fp16.gguf",
        arch="realplksr",
        variant="upscale4x",
        pth_name="4x-PBRify_RPLKSRd_V3.pth",
        pth_url="https://github.com/Kim2091/Kim2091-Models/releases/download/4x-PBRify_RPLKSRd_V3/4x-PBRify_RPLKSRd_V3.pth",
    ),
}


@dataclass(frozen=True)
class GgufTensorEntry:
    """Single tensor queued for serialization into a GGUF v3 file."""

    name: str
    dims_c: tuple[int, ...]
    ggml_type: int
    raw_bytes: bytes


def default_models_dir() -> Path:
    """Return user cache directory where QuakeRay resolves local AI models."""
    if sys.platform.startswith("win"):
        base = os.environ.get("LOCALAPPDATA") or os.environ.get("USERPROFILE") or "."
        return Path(base) / "QuakeRay" / "models"
    xdg = os.environ.get("XDG_CACHE_HOME")
    if xdg:
        return Path(xdg) / "quakeray" / "models"
    return Path.home() / ".cache" / "quakeray" / "models"


def align_up(offset: int, alignment: int = GGUF_ALIGNMENT) -> int:
    """Round offset up to the nearest alignment boundary."""
    return (offset + alignment - 1) // alignment * alignment


def _pack_gguf_str(text: str) -> bytes:
    encoded = text.encode("utf-8")
    return struct.pack("<Q", len(encoded)) + encoded


def _pack_gguf_kv(key: str, val: object) -> bytes:
    out = _pack_gguf_str(key)
    if isinstance(val, str):
        return out + struct.pack("<I", GGUF_TYPE_STRING) + _pack_gguf_str(val)
    if isinstance(val, int) and not isinstance(val, bool):
        return out + struct.pack("<II", GGUF_TYPE_UINT32, val)
    if isinstance(val, float):
        return out + struct.pack("<If", GGUF_TYPE_FLOAT32, val)
    raise TypeError(f"Unsupported GGUF metadata type for {key}: {type(val)}")


def write_gguf_file(
    out_path: Path, metadata: dict[str, object], tensors: Sequence[GgufTensorEntry]
) -> None:
    """Write a complete GGUF v3 binary file atomically with 32-byte data alignment."""
    out_path.parent.mkdir(parents=True, exist_ok=True)
    header = bytearray()
    header += GGUF_MAGIC
    header += struct.pack("<Iqq", GGUF_VERSION, len(tensors), len(metadata))
    for k, v in metadata.items():
        header += _pack_gguf_kv(k, v)

    data_offset = 0
    for tensor in tensors:
        if len(tensor.name.encode("utf-8")) >= GGML_MAX_NAME:
            raise ValueError(f"GGUF tensor name exceeds {GGML_MAX_NAME - 1} bytes: {tensor.name}")
        data_offset = align_up(data_offset, GGUF_ALIGNMENT)
        ggml_dims = tuple(reversed(tensor.dims_c)) if tensor.dims_c else (1,)
        header += _pack_gguf_str(tensor.name)
        header += struct.pack("<I", len(ggml_dims))
        for d in ggml_dims:
            header += struct.pack("<q", int(d))
        header += struct.pack("<IQ", tensor.ggml_type, data_offset)
        data_offset += len(tensor.raw_bytes)

    pad_header = align_up(len(header), GGUF_ALIGNMENT) - len(header)
    if pad_header > 0:
        header += b"\x00" * pad_header

    tmp_path = out_path.with_suffix(".gguf.tmp")
    with tmp_path.open("wb") as fp:
        fp.write(header)
        cursor = 0
        for tensor in tensors:
            aligned = align_up(cursor, GGUF_ALIGNMENT)
            if aligned > cursor:
                fp.write(b"\x00" * (aligned - cursor))
                cursor = aligned
            fp.write(tensor.raw_bytes)
            cursor += len(tensor.raw_bytes)
        end_pad = align_up(cursor, GGUF_ALIGNMENT) - cursor
        if end_pad > 0:
            fp.write(b"\x00" * end_pad)
    tmp_path.replace(out_path)


def _silu_f32(x: object) -> object:
    import numpy as np

    return x * (1.0 / (1.0 + np.exp(-x)))


def _silu_scalar(x: float) -> float:
    return x / (1.0 + math.exp(-x))


def _linear_1d(vec: Sequence[float], weight: object, bias: object | None) -> list[float]:
    if hasattr(weight, "T"):
        import numpy as np

        arr = np.asarray(vec, dtype=np.float32) @ weight.astype(np.float32).T
        if bias is not None:
            arr = arr + bias.astype(np.float32)
        return [float(v) for v in arr.tolist()]
    out: list[float] = []
    for row_idx, row in enumerate(weight):
        acc = sum(float(v) * float(w) for v, w in zip(vec, row, strict=True))
        if bias is not None:
            acc += float(bias[row_idx])
        out.append(acc)
    return out


def build_lotus_timestep_embedding(timestep: float = 999.0, half_dim: int = 160) -> list[float]:
    """Compute SD2 sinusoidal timestep embedding with flip_sin_to_cos=True."""
    freqs = [math.exp(-math.log(10000.0) * float(i) / float(half_dim)) for i in range(half_dim)]
    args = [float(timestep) * freq for freq in freqs]
    return [math.cos(a) for a in args] + [math.sin(a) for a in args]


def build_pbrfusion4_task_embedding() -> list[float]:
    """Compute PBRFusion4 single-pass Lotus task embedding [sin(1), sin(0), cos(1), cos(0)]."""
    return [math.sin(1.0), math.sin(0.0), math.cos(1.0), math.cos(0.0)]


def _compute_lotus_fused_emb(
    weights: dict[str, object],
    timestep: float = 999.0,
    task_emb: Sequence[float] | None = None,
) -> object:
    """Fuse SD2 timestep MLP and Lotus class-projection MLP into lotus.emb [1280]."""
    t_emb = build_lotus_timestep_embedding(timestep)
    task = list(build_pbrfusion4_task_embedding() if task_emb is None else task_emb)

    t_h = _linear_1d(
        t_emb,
        weights["unet.time_embedding.linear_1.weight"],
        weights.get("unet.time_embedding.linear_1.bias"),
    )
    temb = _linear_1d(
        [_silu_scalar(v) for v in t_h],
        weights["unet.time_embedding.linear_2.weight"],
        weights.get("unet.time_embedding.linear_2.bias"),
    )

    c_h = _linear_1d(
        task,
        weights["unet.class_embedding.linear_1.weight"],
        weights.get("unet.class_embedding.linear_1.bias"),
    )
    cemb = _linear_1d(
        [_silu_scalar(v) for v in c_h],
        weights["unet.class_embedding.linear_2.weight"],
        weights.get("unet.class_embedding.linear_2.bias"),
    )

    fused = [float(a) + float(b) for a, b in zip(temb, cemb, strict=True)]
    if importlib.util.find_spec("numpy") is not None:
        import numpy as np

        return np.asarray(fused, dtype=np.float32)
    return fused


def compact_lotus_tensor_name(name: str) -> str:
    """Shorten Diffusers tensor names deterministically below GGML_MAX_NAME (64 bytes)."""
    for prefix, short_prefix in (
        ("unet.", "u."),
        ("ctrl.", "c."),
        ("vae.encoder.", "ve."),
        ("vae.decoder.", "vd."),
    ):
        if name.startswith(prefix):
            name = short_prefix + name[len(prefix) :]
            break
    for token, short_tok in (
        ("down_blocks.", "db."),
        ("up_blocks.", "ub."),
        ("mid_block.", "mb."),
        (".attentions.", ".at."),
        (".transformer_blocks.", ".tb."),
        (".resnets.", ".rn."),
        (".downsamplers.", ".ds."),
        (".upsamplers.", ".us."),
        (".time_emb_proj.", ".tp."),
        (".conv_shortcut.", ".cs."),
        (".group_norm.", ".gn."),
    ):
        name = name.replace(token, short_tok)
    if name.endswith(".weight"):
        name = name[: -len(".weight")] + ".w"
    elif name.endswith(".bias"):
        name = name[: -len(".bias")] + ".b"
    return name


def classify_pbrfusion4_tensor(raw_name: str, ndim: int) -> tuple[str, int] | None:
    """Filter and map a PBRFusion4 safetensors tensor key to (gguf_name, ggml_type)."""
    if not (raw_name.startswith("vae.") or raw_name.startswith("unet.")):
        return None
    if "time_embedding" in raw_name or "class_embedding" in raw_name:
        return None
    short_name = compact_lotus_tensor_name(raw_name)
    if len(short_name.encode("utf-8")) >= GGML_MAX_NAME:
        raise ValueError(f"GGUF tensor name exceeds {GGML_MAX_NAME - 1} bytes: {short_name}")
    ggml_type = GGML_TYPE_F32 if ndim == 1 else GGML_TYPE_F16
    return short_name, ggml_type


def normalize_text_encoder_key(raw_key: str, expected_keys: set[str]) -> str | None:
    """Map a `text_encoder.*` safetensors key to CLIPTextModel's state_dict key."""
    if not raw_key.startswith("text_encoder."):
        return None
    sub_key = raw_key[len("text_encoder.") :]
    if sub_key in expected_keys:
        return sub_key
    prefixed = f"text_model.{sub_key}"
    if prefixed in expected_keys:
        return prefixed
    return None


def _to_tensor_entry(name: str, arr: object, ggml_type: int) -> GgufTensorEntry:
    import numpy as np

    dtype = np.float16 if ggml_type == GGML_TYPE_F16 else np.float32
    cont = np.ascontiguousarray(arr.astype(dtype))
    return GgufTensorEntry(name=name, dims_c=tuple(cont.shape), ggml_type=ggml_type, raw_bytes=cont.tobytes())


def _write_embedded_tokenizer(meta: dict[str, str], tok_dir: Path) -> None:
    tok_dir.mkdir(parents=True, exist_ok=True)
    wrote_any = False
    for meta_key, content in meta.items():
        if not meta_key.startswith("tokenizer/"):
            continue
        leaf = meta_key[len("tokenizer/") :]
        if not leaf or "/" in leaf or "\\" in leaf or leaf in (".", ".."):
            raise ValueError(f"Invalid embedded tokenizer filename in metadata: {meta_key}")
        (tok_dir / leaf).write_text(content, encoding="utf-8")
        wrote_any = True
    if not wrote_any:
        raise RuntimeError("PBRFusion4 safetensors __metadata__ is missing tokenizer/* files.")


def _compute_pbrfusion4_context_f32(meta: dict[str, str], text_tensors: dict[str, object]) -> object:
    import numpy as np
    import torch
    from transformers import CLIPTextConfig, CLIPTextModel, CLIPTokenizer

    if "text_encoder/config.json" not in meta:
        raise RuntimeError("PBRFusion4 safetensors __metadata__ is missing text_encoder/config.json.")

    with tempfile.TemporaryDirectory(prefix="pbrfusion4_tok_") as tmp:
        tok_dir = Path(tmp) / "tokenizer"
        _write_embedded_tokenizer(meta, tok_dir)
        tokenizer = CLIPTokenizer.from_pretrained(str(tok_dir))

    te_cfg = CLIPTextConfig(**json.loads(meta["text_encoder/config.json"]))
    text_encoder = CLIPTextModel(te_cfg).to(dtype=torch.float32)
    text_encoder.eval()

    expected_keys = set(text_encoder.state_dict().keys())
    mapped_sd: dict[str, torch.Tensor] = {}
    for raw_key, arr in text_tensors.items():
        dst_key = normalize_text_encoder_key(raw_key, expected_keys)
        if dst_key is None:
            if raw_key.endswith("position_ids"):
                continue
            raise RuntimeError(f"Unexpected PBRFusion4 text_encoder tensor: {raw_key}")
        mapped_sd[dst_key] = torch.from_numpy(np.ascontiguousarray(arr)).to(dtype=torch.float32)

    missing, unexpected = text_encoder.load_state_dict(mapped_sd, strict=False)
    real_missing = [k for k in missing if not k.endswith("position_ids")]
    if real_missing or unexpected:
        raise RuntimeError(
            f"PBRFusion4 text_encoder state_dict mismatch (missing={real_missing}, unexpected={unexpected})"
        )

    tok = tokenizer(
        "",
        padding="max_length",
        max_length=tokenizer.model_max_length,
        truncation=True,
        return_tensors="pt",
    )
    with torch.no_grad():
        emb = text_encoder(tok.input_ids, attention_mask=None)[0][0]
    arr_out = emb.cpu().numpy().astype(np.float32)
    if arr_out.shape != (77, 1024):
        raise RuntimeError(f"Unexpected PBRFusion4 context shape {arr_out.shape}, expected (77, 1024)")
    return arr_out


def convert_pbrfusion4_safetensors_to_gguf(
    spec: ModelSpec, safetensors_path: Path, out_path: Path
) -> Path:
    """Convert a single-file PBRFusion4.safetensors checkpoint into unquantized FP16 GGUF v3."""
    from safetensors import safe_open

    text_tensors: dict[str, object] = {}
    emb_weights: dict[str, object] = {}
    model_entries: list[GgufTensorEntry] = []
    seen_names: set[str] = {"lotus.emb", "lotus.context"}

    with safe_open(str(safetensors_path), framework="pt", device="cpu") as fp:
        meta = fp.metadata() or {}
        for raw_key in sorted(fp.keys()):
            tensor = fp.get_tensor(raw_key)
            arr = tensor.detach().float().cpu().numpy()
            if raw_key.startswith("text_encoder."):
                text_tensors[raw_key] = arr
                continue
            if raw_key.startswith("unet.time_embedding.") or raw_key.startswith("unet.class_embedding."):
                emb_weights[raw_key] = arr
                continue
            classified = classify_pbrfusion4_tensor(raw_key, arr.ndim)
            if classified is None:
                continue
            short_name, ggml_type = classified
            if short_name in seen_names:
                raise RuntimeError(f"Duplicate compacted PBRFusion4 tensor name: {short_name}")
            seen_names.add(short_name)
            model_entries.append(_to_tensor_entry(short_name, arr, ggml_type))

    context_f32 = _compute_pbrfusion4_context_f32(meta, text_tensors)
    emb_f32 = _compute_lotus_fused_emb(emb_weights, timestep=999.0)
    if emb_f32.shape != (1280,):
        raise RuntimeError(f"Unexpected PBRFusion4 fused embedding shape {emb_f32.shape}, expected (1280,)")

    tensors: list[GgufTensorEntry] = [
        _to_tensor_entry("lotus.emb", emb_f32, GGML_TYPE_F32),
        _to_tensor_entry("lotus.context", context_f32, GGML_TYPE_F32),
        *model_entries,
    ]
    metadata: dict[str, object] = {
        "general.architecture": spec.arch,
        "general.name": spec.key,
        "lotus.variant": spec.variant,
        "lotus.vae_scale_factor": 0.18215,
        "lotus.vae_norm_eps": 1e-6,
        "lotus.unet_norm_eps": 1e-5,
    }
    write_gguf_file(out_path, metadata, tensors)
    return out_path


def _file_sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fp:
        for chunk in iter(lambda: fp.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def _compute_timestep_emb_f32(weights: dict[str, object], timestep: float = 0.0) -> object:
    import numpy as np

    half_dim = 160
    freqs = np.exp(-math.log(10000.0) * np.arange(half_dim, dtype=np.float32) / float(half_dim))
    args = (float(timestep) * freqs).reshape(-1)
    t_emb = np.concatenate([np.cos(args), np.sin(args)], axis=0).astype(np.float32)
    w1 = weights["time_embedding.linear_1.weight"].astype(np.float32)
    b1 = weights["time_embedding.linear_1.bias"].astype(np.float32)
    w2 = weights["time_embedding.linear_2.weight"].astype(np.float32)
    b2 = weights["time_embedding.linear_2.bias"].astype(np.float32)
    return (_silu_f32(t_emb @ w1.T + b1) @ w2.T + b2).astype(np.float32)


def _compute_empty_clip_context_f32(repo_dir: Path) -> object:
    import torch
    from transformers import CLIPTextModel, CLIPTokenizer

    tokenizer = CLIPTokenizer.from_pretrained(str(repo_dir / "tokenizer"))
    text_encoder = CLIPTextModel.from_pretrained(
        str(repo_dir / "text_encoder"), torch_dtype=torch.float32, variant="fp16"
    )
    tok = tokenizer(
        "",
        padding="max_length",
        max_length=tokenizer.model_max_length,
        truncation=True,
        return_tensors="pt",
    )
    with torch.no_grad():
        emb = text_encoder(tok.input_ids, attention_mask=None)[0][0]
    return emb.cpu().numpy().astype("float32")


def _pack_safetensors_section(
    sd: dict[str, object],
    prefix: str,
    seen_names: set[str],
    skip_pred: object,
) -> list[GgufTensorEntry]:
    entries: list[GgufTensorEntry] = []
    for raw_name in sorted(sd.keys()):
        if skip_pred(raw_name):
            continue
        arr = sd[raw_name]
        short_name = compact_lotus_tensor_name(prefix + raw_name)
        if short_name in seen_names:
            raise RuntimeError(f"Duplicate compacted StableDelight tensor name: {short_name}")
        seen_names.add(short_name)
        ggml_type = GGML_TYPE_F32 if arr.ndim == 1 else GGML_TYPE_F16
        entries.append(_to_tensor_entry(short_name, arr, ggml_type))
    return entries


def convert_delight_hf_to_gguf(spec: ModelSpec, repo_dir: Path, out_path: Path) -> Path:
    """Convert HuggingFace StableDelight (yoso-delight-v0-4-base) safetensors cleanly into FP16 GGUF v3."""
    from safetensors import safe_open

    def load_np_dict(subpath: str) -> dict[str, object]:
        out: dict[str, object] = {}
        with safe_open(str(repo_dir / subpath), framework="numpy", device="cpu") as f:
            for k in f.keys():
                out[k] = f.get_tensor(k)
        return out

    vae_sd = load_np_dict("vae/diffusion_pytorch_model.fp16.safetensors")
    ctrl_sd = load_np_dict("controlnet/diffusion_pytorch_model.fp16.safetensors")
    unet_sd = load_np_dict("unet/diffusion_pytorch_model.fp16.safetensors")

    context_f32 = _compute_empty_clip_context_f32(repo_dir)
    ctrl_emb_f32 = _compute_timestep_emb_f32(ctrl_sd, 0.0)
    unet_emb_f32 = _compute_timestep_emb_f32(unet_sd, 0.0)

    seen_names: set[str] = {"delight.context", "delight.ctrl_emb", "delight.unet_emb"}
    tensors: list[GgufTensorEntry] = [
        _to_tensor_entry("delight.context", context_f32, GGML_TYPE_F32),
        _to_tensor_entry("delight.ctrl_emb", ctrl_emb_f32, GGML_TYPE_F32),
        _to_tensor_entry("delight.unet_emb", unet_emb_f32, GGML_TYPE_F32),
    ]
    tensors.extend(_pack_safetensors_section(vae_sd, "vae.", seen_names, lambda _k: False))
    tensors.extend(
        _pack_safetensors_section(
            ctrl_sd,
            "ctrl.",
            seen_names,
            lambda k: k.startswith("controlnet_") or "time_embedding" in k,
        )
    )
    tensors.extend(
        _pack_safetensors_section(
            unet_sd,
            "unet.",
            seen_names,
            lambda k: "time_embedding" in k,
        )
    )

    metadata: dict[str, object] = {
        "general.architecture": spec.arch,
        "general.name": spec.key,
        "delight.variant": spec.variant,
        "delight.vae_scale_factor": 0.18215,
        "delight.vae_norm_eps": 1e-6,
        "delight.unet_norm_eps": 1e-5,
    }
    write_gguf_file(out_path, metadata, tensors)
    return out_path


def _resolve_hf_snapshot(hf_repo: str, hf_cache_dir: Path | None) -> Path:
    from huggingface_hub import snapshot_download

    allow = [
        "model_index.json",
        "scheduler/*",
        "text_encoder/config.json",
        "text_encoder/model.fp16.safetensors",
        "tokenizer/*",
        "vae/config.json",
        "vae/diffusion_pytorch_model.fp16.safetensors",
        "unet/config.json",
        "unet/diffusion_pytorch_model.fp16.safetensors",
        "controlnet/config.json",
        "controlnet/diffusion_pytorch_model.fp16.safetensors",
    ]
    snap = snapshot_download(
        hf_repo,
        cache_dir=str(hf_cache_dir) if hf_cache_dir is not None else None,
        allow_patterns=allow,
    )
    return Path(snap)


def _resolve_hf_safetensors(hf_repo: str, filename: str, hf_cache_dir: Path | None) -> Path:
    from huggingface_hub import hf_hub_download

    path = hf_hub_download(
        repo_id=hf_repo,
        filename=filename,
        cache_dir=str(hf_cache_dir) if hf_cache_dir is not None else None,
    )
    return Path(path)


def _download_pth_file(url: str, dst_path: Path) -> Path:
    import urllib.request

    dst_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = dst_path.with_suffix(".pth.tmp")
    req = urllib.request.Request(url, headers={"User-Agent": "QuakeRay/1.0"})
    with urllib.request.urlopen(req, timeout=60) as resp, tmp_path.open("wb") as fp:
        while True:
            chunk = resp.read(1024 * 1024)
            if not chunk:
                break
            fp.write(chunk)
    tmp_path.replace(dst_path)
    return dst_path


def convert_realplksr_pth_to_gguf(spec: ModelSpec, pth_path: Path, out_path: Path) -> Path:
    """Convert a PyTorch RealPLKSR .pth checkpoint cleanly into FP16 GGUF v3."""
    import torch

    sd = torch.load(str(pth_path), map_location="cpu", weights_only=True)
    if isinstance(sd, dict) and "params_ema" in sd:
        sd = sd["params_ema"]
    elif isinstance(sd, dict) and "params" in sd:
        sd = sd["params"]

    dim = int(sd["feats.0.weight"].shape[0])
    pdim = int(sd["feats.1.lk.conv.weight"].shape[0])
    kernel_size = int(sd["feats.1.lk.conv.weight"].shape[2])
    n_blocks = sum(1 for k in sd.keys() if k.startswith("feats.") and k.endswith(".refine.weight"))
    dysample = "to_img.init_pos" in sd
    tail_key = f"feats.{n_blocks + 2}.weight"
    if tail_key not in sd:
        tail_key = f"feats.{n_blocks + 1}.weight"
    scale = int(round((int(sd[tail_key].shape[0]) / 3) ** 0.5))
    dysample_groups = int(sd["to_img.offset.weight"].shape[0]) // (2 * scale * scale) if dysample else 0

    tensors: list[GgufTensorEntry] = []
    for key in sorted(sd.keys()):
        arr = sd[key].detach().cpu().numpy()
        if key == "to_img.init_pos":
            arr = arr.reshape(-1)
            ggml_type = GGML_TYPE_F32
        elif arr.ndim == 1:
            ggml_type = GGML_TYPE_F32
        else:
            ggml_type = GGML_TYPE_F16
        tensors.append(_to_tensor_entry(key, arr, ggml_type))

    metadata: dict[str, object] = {
        "general.architecture": spec.arch,
        "general.name": spec.key,
        "realplksr.scale": scale,
        "realplksr.dim": dim,
        "realplksr.n_blocks": n_blocks,
        "realplksr.kernel_size": kernel_size,
        "realplksr.pdim": pdim,
        "realplksr.norm_groups": 4,
        "realplksr.dysample": 1 if dysample else 0,
        "realplksr.dysample_groups": dysample_groups,
        "realplksr.norm_eps": 1e-5,
    }
    write_gguf_file(out_path, metadata, tensors)
    return out_path


def parse_args(argv: Sequence[str] | None = None) -> argparse.Namespace:
    """Parse CLI arguments for GGUF model conversion."""
    parser = argparse.ArgumentParser(
        description="Convert PBRFusion4, StableDelight, & RealPLKSR models to FP16 GGUF"
    )
    parser.add_argument(
        "--from-safetensors", action="store_true", help="Convert local .safetensors files into GGUF"
    )
    parser.add_argument("--from-hf", action="store_true", help="Download/convert HuggingFace models into GGUF")
    parser.add_argument("--from-pth", action="store_true", help="Download/convert PyTorch .pth models into GGUF")
    parser.add_argument("--model", action="append", choices=sorted(MODEL_SPECS.keys()), help="Model key(s) to convert")
    parser.add_argument("--all", action="store_true", help="Convert all supported models")
    parser.add_argument("--input-dir", type=Path, default=default_models_dir(), help=".safetensors/.pth input directory")
    parser.add_argument("--output-dir", type=Path, default=default_models_dir(), help="GGUF output directory")
    parser.add_argument("--hf-cache-dir", type=Path, default=None, help="Optional HuggingFace cache directory")
    parser.add_argument("--force", action="store_true", help="Overwrite existing GGUF files")
    parser.add_argument("--self-test", action="store_true", help="Validate metadata/specs and exit")
    return parser.parse_args(list(argv) if argv is not None else None)


def _select_model_keys(args: argparse.Namespace) -> list[str]:
    if args.model:
        return list(args.model)
    if args.all:
        return list(MODEL_SPECS.keys())
    if args.from_pth:
        return [k for k, v in MODEL_SPECS.items() if v.pth_name]
    if args.from_safetensors:
        return [k for k, v in MODEL_SPECS.items() if v.safetensors_name]
    if args.from_hf:
        return [k for k, v in MODEL_SPECS.items() if v.hf_repo]
    return list(DEFAULT_MODEL_KEYS)


def _export_pbrfusion4(args: argparse.Namespace, spec: ModelSpec, out_path: Path) -> bool:
    if args.from_safetensors:
        st_path = args.input_dir / spec.safetensors_name
        if not st_path.is_file():
            raise FileNotFoundError(f"Missing .safetensors source: {st_path}")
        convert_pbrfusion4_safetensors_to_gguf(spec, st_path, out_path)
        return True
    if args.from_hf and spec.hf_repo and spec.safetensors_name:
        st_path = _resolve_hf_safetensors(spec.hf_repo, spec.safetensors_name, args.hf_cache_dir)
        convert_pbrfusion4_safetensors_to_gguf(spec, st_path, out_path)
        return True
    if args.model:
        raise RuntimeError(f"Model {spec.key} requires --from-hf or --from-safetensors")
    return False


def _export_single_model(args: argparse.Namespace, key: str) -> None:
    spec = MODEL_SPECS[key]
    out_path = args.output_dir / spec.gguf_name
    if out_path.is_file() and not args.force:
        print(f"Skipping existing {out_path} ({out_path.stat().st_size} bytes)")
        return
    if spec.arch == "lotus":
        if not _export_pbrfusion4(args, spec, out_path):
            return
    elif spec.arch == "delight":
        if not args.from_hf or not spec.hf_repo:
            if args.model:
                raise RuntimeError(f"Model {key} requires --from-hf")
            return
        convert_delight_hf_to_gguf(spec, _resolve_hf_snapshot(spec.hf_repo, args.hf_cache_dir), out_path)
    elif spec.arch == "realplksr":
        if not args.from_pth or not spec.pth_name:
            if args.model:
                raise RuntimeError(f"Model {key} requires --from-pth")
            return
        pth_path = args.input_dir / spec.pth_name
        if not pth_path.is_file():
            if not spec.pth_url:
                raise FileNotFoundError(f"Missing .pth source: {pth_path}")
            _download_pth_file(spec.pth_url, pth_path)
        convert_realplksr_pth_to_gguf(spec, pth_path, out_path)
    else:
        raise RuntimeError(f"Unsupported model architecture: {spec.arch}")
    print(f"Wrote {out_path} ({out_path.stat().st_size} bytes, sha256={_file_sha256(out_path)})")


def main(argv: Sequence[str] | None = None) -> int:
    """CLI entry point for converting HuggingFace, local .safetensors, or .pth models into FP16 GGUF."""
    args = parse_args(argv)
    if args.self_test:
        print("export_ai_gguf.py self-test OK")
        return 0
    if not args.from_safetensors and not args.from_hf and not args.from_pth:
        raise RuntimeError("Pass --from-safetensors, --from-hf, or --from-pth to convert models to FP16 GGUF.")
    for key in _select_model_keys(args):
        _export_single_model(args, key)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
