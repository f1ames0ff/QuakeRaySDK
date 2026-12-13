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

"""Unit tests for the GGUF converter without requiring heavy ML packages."""

from __future__ import annotations

import math
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import export_ai_gguf as mod  # noqa: E402


class ExportAiGgufTests(unittest.TestCase):
    """Tests GGUF v3 binary framing, PBRFusion4 metadata, embeddings, and tensor packing."""

    def test_self_test_and_specs(self) -> None:
        self.assertEqual(mod.main(["--self-test"]), 0)
        self.assertEqual(
            set(mod.MODEL_SPECS.keys()),
            {
                "pbrfusion4",
                "yoso-delight-v0-4-base",
                "4x-pbrify-rplksrd-v3",
            },
        )
        self.assertEqual(mod.DEFAULT_MODEL_KEYS, ("pbrfusion4",))
        pbr = mod.MODEL_SPECS["pbrfusion4"]
        self.assertEqual((pbr.arch, pbr.variant, pbr.gguf_name), ("lotus", "pbrfusion4", "pbrfusion4-fp16.gguf"))
        for key, spec in mod.MODEL_SPECS.items():
            self.assertEqual(spec.key, key)
            self.assertTrue(spec.gguf_name.endswith("-fp16.gguf"))

    def test_write_gguf_file_header_and_alignment(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            out_file = Path(tmp) / "tiny.gguf"
            raw_a = struct.pack("<6f", 1.0, 2.0, 3.0, 4.0, 5.0, 6.0)
            raw_b = struct.pack("<2H", 0x3C00, 0x4000)
            tensors = [
                mod.GgufTensorEntry("a.bias", (6,), mod.GGML_TYPE_F32, raw_a),
                mod.GgufTensorEntry("b.weight", (2, 1), mod.GGML_TYPE_F16, raw_b),
            ]
            meta = {"general.architecture": "lotus", "lotus.variant": "pbrfusion4", "lotus.vae_scale_factor": 0.18215}
            mod.write_gguf_file(out_file, meta, tensors)
            blob = out_file.read_bytes()
            self.assertTrue(blob.startswith(b"GGUF"))
            ver, n_tensors, n_kv = struct.unpack_from("<Iqq", blob, 4)
            self.assertEqual((ver, n_tensors, n_kv), (3, 2, 3))
            self.assertEqual(len(blob) % mod.GGUF_ALIGNMENT, 0)
            self.assertIn(raw_b, blob)

    def test_pbrfusion4_embeddings_and_fused_mlp(self) -> None:
        t_emb = mod.build_lotus_timestep_embedding(999.0, half_dim=160)
        self.assertEqual(len(t_emb), 320)
        self.assertAlmostEqual(t_emb[0], math.cos(999.0), places=6)
        self.assertAlmostEqual(t_emb[160], math.sin(999.0), places=6)

        task_emb = mod.build_pbrfusion4_task_embedding()
        self.assertEqual(len(task_emb), 4)
        self.assertAlmostEqual(task_emb[0], math.sin(1.0), places=7)
        self.assertAlmostEqual(task_emb[1], 0.0, places=7)
        self.assertAlmostEqual(task_emb[2], math.cos(1.0), places=7)
        self.assertAlmostEqual(task_emb[3], 1.0, places=7)

        w_t1 = [[0.25 if col == 0 else 0.0 for col in range(320)] for _ in range(2)]
        b_t1 = [0.1, -0.2]
        w_t2 = [[0.5, -0.5], [1.0, 0.25]]
        b_t2 = [0.05, -0.1]
        w_c1 = [[0.3, 0.0, -0.2, 0.4], [-0.1, 0.0, 0.5, -0.3]]
        b_c1 = [0.0, 0.2]
        w_c2 = [[0.7, 0.1], [-0.2, 0.6]]
        b_c2 = [0.02, -0.04]

        weights: dict[str, object] = {
            "unet.time_embedding.linear_1.weight": w_t1,
            "unet.time_embedding.linear_1.bias": b_t1,
            "unet.time_embedding.linear_2.weight": w_t2,
            "unet.time_embedding.linear_2.bias": b_t2,
            "unet.class_embedding.linear_1.weight": w_c1,
            "unet.class_embedding.linear_1.bias": b_c1,
            "unet.class_embedding.linear_2.weight": w_c2,
            "unet.class_embedding.linear_2.bias": b_c2,
        }
        fused = mod._compute_lotus_fused_emb(weights, timestep=999.0, task_emb=task_emb)
        self.assertEqual(len(fused), 2)

        def silu(x: float) -> float:
            return x / (1.0 + math.exp(-x))

        t1 = [silu(0.25 * math.cos(999.0) + b_t1[0]), silu(0.25 * math.cos(999.0) + b_t1[1])]
        exp_t = [w_t2[0][0] * t1[0] + w_t2[0][1] * t1[1] + b_t2[0], w_t2[1][0] * t1[0] + w_t2[1][1] * t1[1] + b_t2[1]]
        c1 = [
            silu(sum(w_c1[0][i] * task_emb[i] for i in range(4)) + b_c1[0]),
            silu(sum(w_c1[1][i] * task_emb[i] for i in range(4)) + b_c1[1]),
        ]
        exp_c = [w_c2[0][0] * c1[0] + w_c2[0][1] * c1[1] + b_c2[0], w_c2[1][0] * c1[0] + w_c2[1][1] * c1[1] + b_c2[1]]
        self.assertAlmostEqual(float(fused[0]), exp_t[0] + exp_c[0], places=5)
        self.assertAlmostEqual(float(fused[1]), exp_t[1] + exp_c[1], places=5)

    def test_pbrfusion4_tensor_classification_and_text_encoder_keys(self) -> None:
        self.assertIsNone(mod.classify_pbrfusion4_tensor("text_encoder.embeddings.weight", 2))
        self.assertIsNone(mod.classify_pbrfusion4_tensor("unet.time_embedding.linear_1.weight", 2))
        self.assertIsNone(mod.classify_pbrfusion4_tensor("unet.class_embedding.linear_2.bias", 1))
        self.assertEqual(mod.classify_pbrfusion4_tensor("vae.encoder.conv_norm_out.bias", 1), ("ve.conv_norm_out.b", mod.GGML_TYPE_F32))
        self.assertEqual(
            mod.classify_pbrfusion4_tensor("unet.up_blocks.3.attentions.2.transformer_blocks.0.attn2.to_out.0.weight", 2),
            ("u.ub.3.at.2.tb.0.attn2.to_out.0.w", mod.GGML_TYPE_F16),
        )

        expected = {"text_model.embeddings.token_embedding.weight", "text_model.final_layer_norm.weight"}
        self.assertEqual(
            mod.normalize_text_encoder_key("text_encoder.embeddings.token_embedding.weight", expected),
            "text_model.embeddings.token_embedding.weight",
        )
        self.assertEqual(
            mod.normalize_text_encoder_key("text_encoder.text_model.final_layer_norm.weight", expected),
            "text_model.final_layer_norm.weight",
        )
        self.assertIsNone(mod.normalize_text_encoder_key("unet.conv_in.weight", expected))

    def test_compact_lotus_name_and_ggml_max_name_guard(self) -> None:
        long_name = "unet.up_blocks.3.attentions.2.transformer_blocks.0.attn2.to_out.0.weight"
        short_name = mod.compact_lotus_tensor_name(long_name)
        self.assertEqual(short_name, "u.ub.3.at.2.tb.0.attn2.to_out.0.w")
        self.assertLess(len(short_name.encode("utf-8")), mod.GGML_MAX_NAME)

        with tempfile.TemporaryDirectory() as tmp:
            too_long = "a" * mod.GGML_MAX_NAME
            raw = struct.pack("<f", 1.0)
            with self.assertRaises(ValueError):
                mod.write_gguf_file(
                    Path(tmp) / "bad.gguf",
                    {"general.architecture": "lotus"},
                    [mod.GgufTensorEntry(too_long, (1,), mod.GGML_TYPE_F32, raw)],
                )


if __name__ == "__main__":
    unittest.main()
