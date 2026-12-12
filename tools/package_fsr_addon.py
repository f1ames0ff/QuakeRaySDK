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

"""Package the AMD FSR 4.1.2 + Frame Generation 4.0.2 Vulkan add-on archive."""

import argparse
import hashlib
from pathlib import Path
import sys
import zipfile


REQUIRED_WIN_DLLS = (
    "amd_fidelityfx_loader_vk.dll",
    "amd_fidelityfx_upscaler_vk.dll",
    "amd_fidelityfx_framegeneration_vk.dll",
)

README_TEXT = """QuakeRaySDK — AMD FSR 4.1.2 + Frame Generation 4.0.2 Vulkan Add-on
===================================================================

Installation:
  Extract all files from this archive directly next to the game/editor
  executable (e.g. vkquake-rt.exe or quakerayeditor.exe), or into an
  `ffx/` subfolder next to it.

  The engine loads `amd_fidelityfx_loader_vk.dll` dynamically at startup.
  If this add-on is removed, the engine automatically falls back to the
  open-source FSR 3.1.6 / FG 3.1.7 provider or its built-in TAAU.

License:
  These prebuilt signed binaries are redistributed from the AMD FidelityFX
  SDK under AMD's MIT Binary Redistribution Exception (see LICENSE-AMD-FFX.md).
"""


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--sdk-root",
        type=Path,
        required=True,
        help="Path to FidelityFX-SDK-2.4.0/Kits/FidelityFX",
    )
    parser.add_argument(
        "--out",
        type=Path,
        default=Path("build/QuakeRay-FSR4.1.2-FG4.0.2-Vulkan-Addon-win64.zip"),
        help="Output .zip archive path",
    )
    args = parser.parse_args()

    signedbin = args.sdk_root / "signedbin"
    license_md = args.sdk_root / "docs" / "license.md"

    missing = [name for name in REQUIRED_WIN_DLLS if not (signedbin / name).is_file()]
    if missing:
        joined = ", ".join(missing)
        print(f"error: missing signed binaries in {signedbin}: {joined}", file=sys.stderr)
        return 1

    args.out.parent.mkdir(parents=True, exist_ok=True)
    manifest_lines = []
    with zipfile.ZipFile(args.out, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for name in REQUIRED_WIN_DLLS:
            src = signedbin / name
            zf.write(src, arcname=name)
            manifest_lines.append(f"{sha256_file(src)}  {name}")
        if license_md.is_file():
            zf.write(license_md, arcname="LICENSE-AMD-FFX.md")
        zf.writestr("README.txt", README_TEXT)
        zf.writestr("SHA256SUMS.txt", "\n".join(manifest_lines) + "\n")

    print(f"Packaged {args.out} ({args.out.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
