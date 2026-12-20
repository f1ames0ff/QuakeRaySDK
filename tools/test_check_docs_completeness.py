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

"""Unit tests for tools/check_docs_completeness.py."""

from pathlib import Path
import shutil
import tempfile
import unittest

import check_docs_completeness as cdc


class CheckDocsCompletenessTests(unittest.TestCase):
    def setUp(self) -> None:
        self.sdk_root = Path(__file__).resolve().parent.parent

    def test_repository_docs_pass_100_percent_coverage(self) -> None:
        errors = cdc.validate_sdk_docs(self.sdk_root)
        self.assertEqual(errors, [], "\n".join(errors))

    def test_detects_brace_shorthand_and_unknown_function(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = Path(tmp)
            (tmp_root / "Include" / "qray").mkdir(parents=True)
            (tmp_root / "editor").mkdir(parents=True)
            shutil.copytree(
                self.sdk_root / "Include" / "qray",
                tmp_root / "Include" / "qray",
                dirs_exist_ok=True,
            )
            shutil.copy2(self.sdk_root / "editor" / "Scene.h", tmp_root / "editor" / "Scene.h")
            shutil.copy2(self.sdk_root / "CMakeLists.txt", tmp_root / "CMakeLists.txt")
            shutil.copytree(self.sdk_root / "docs", tmp_root / "docs")

            target = tmp_root / "docs" / "features" / "spatial-audio.md"
            original = target.read_text(encoding="utf-8")
            bad_line = (
                "\nBad shorthand `qrAudioClass{AttenuationScale,GainBoost}` "
                "and `qrNonExistentApi()`.\n"
            )
            target.write_text(original + bad_line, encoding="utf-8")

            errors = cdc.validate_sdk_docs(tmp_root)
            joined = "\n".join(errors)
            self.assertIn("brace-compressed code shorthand", joined)
            self.assertIn("qrNonExistentApi", joined)

    def test_detects_section_id_mismatch_and_missing_install_header(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = Path(tmp)
            shutil.copytree(self.sdk_root / "Include", tmp_root / "Include")
            (tmp_root / "editor").mkdir()
            shutil.copy2(self.sdk_root / "editor" / "Scene.h", tmp_root / "editor" / "Scene.h")
            shutil.copytree(self.sdk_root / "docs", tmp_root / "docs")

            cmake_txt = (self.sdk_root / "CMakeLists.txt").read_text(encoding="utf-8")
            (tmp_root / "CMakeLists.txt").write_text(
                cmake_txt.replace("Include/qray/effects_policy.h", ""),
                encoding="utf-8",
            )

            ups = tmp_root / "docs" / "features" / "upscaling-hdr-and-readback.md"
            ups_txt = ups.read_text(encoding="utf-8")
            ups.write_text(
                ups_txt.replace("| `UPS-06` | PASS", "| `UPS-99` | PASS"),
                encoding="utf-8",
            )

            errors = cdc.validate_sdk_docs(tmp_root)
            joined = "\n".join(errors)
            self.assertIn("Include/qray/effects_policy.h", joined)
            self.assertIn("Section 3 IDs", joined)


if __name__ == "__main__":
    unittest.main()
