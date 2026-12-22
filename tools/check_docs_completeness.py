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

"""Verify completeness, symbol accuracy, structure, links, and CMake install rules of SDK docs."""

import argparse
from pathlib import Path
import re
import sys

INTERNAL_DETAIL_STRUCTS = frozenset(
    {
        "Alias",
        "BornHiddenEntry",
        "Cand",
        "Continuous",
        "Entry",
        "Impl",
        "Instance",
        "Nozzle",
        "Puff",
        "Rule",
        "Source",
        "Table",
        "Vec3",
        "object",
    }
)

INTERNAL_EDITOR_DISMEMBER_PREFIXES = (
    "QR_MeshCut_",
    "QR_DismemberPresets_BasisToEulerXYZDeg",
    "QR_DismemberPresets_ComputeCutBasis",
    "QR_DismemberPresets_EulerXYZDegToBasis",
    "QR_DismemberPresets_FormatArrayYaml",
    "QR_DismemberPresets_FormatYaml",
    "QR_DismemberPresets_FreeArray",
    "QR_DismemberPresets_FreeBuffer",
    "QR_DismemberPresets_FreeSnapshot",
    "QR_DismemberPresets_GetByIndex",
    "QR_DismemberPresets_InitDefaultCut",
    "QR_DismemberPresets_ParseYamlToArray",
    "QR_DismemberPresets_Remove",
    "QR_DismemberPresets_RestoreSnapshot",
    "QR_DismemberPresets_TakeSnapshot",
    "QR_DismemberPresets_Upsert",
    "QR_DismemberPresets_WriteFile",
)

FORBIDDEN_SUBSTRINGS = (
    "fx.Emitters(",
    "fx.VectorFields(",
    "Quake/qr_editor_adapter.cpp",
    "tests/qr_parity_tests.c",
    "Quake/screen.c",
)


def strip_c_comments(source: str) -> str:
    no_block = re.sub(r"/\*.*?\*/", "", source, flags=re.DOTALL)
    return re.sub(r"//.*", "", no_block)


def is_internal_dismember_helper(name: str) -> bool:
    return any(name.startswith(prefix) for prefix in INTERNAL_EDITOR_DISMEMBER_PREFIXES)


SDK_SYMBOL_RE = re.compile(r"\b(qr[A-Z][A-Za-z0-9_]*|qray[A-Z][A-Za-z0-9_]*|QR_[A-Za-z0-9_]+)\b")
SDK_CALL_RE = re.compile(
    r"\b(qr[A-Z][A-Za-z0-9_]*|qray[A-Z][A-Za-z0-9_]*|QR_[A-Za-z0-9_]+)\s*\("
)
SDK_STRUCT_RE = re.compile(
    r"\b(?:typedef\s+struct|struct|class)\s+([A-Za-z_][A-Za-z0-9_]*)\b"
)
ADAPTER_MEMBER_RE = re.compile(
    r"\(\*([A-Za-z0-9_]+)\)|([A-Za-z_][A-Za-z0-9_]*)\s*(?:=\s*nullptr)?\s*;"
)


def collect_header_symbols(sdk_root: Path) -> tuple[set[str], set[str]]:
    funcs: set[str] = set()
    structs: set[str] = set()
    for hdr in sorted((sdk_root / "Include" / "qray").glob("*.h")):
        clean = strip_c_comments(hdr.read_text(encoding="utf-8"))
        for match in SDK_CALL_RE.finditer(clean):
            sym = match.group(1)
            if not sym.isupper() and not sym.startswith("QR_ENUM"):
                funcs.add(sym)
        for match in SDK_STRUCT_RE.finditer(clean):
            st = match.group(1)
            if not st.endswith("_s") and st not in INTERNAL_DETAIL_STRUCTS:
                structs.add(st)
    return funcs, structs


def collect_editor_adapter_members(sdk_root: Path) -> set[str]:
    scene_header = sdk_root / "editor" / "Scene.h"
    if not scene_header.is_file():
        return set()
    clean = strip_c_comments(scene_header.read_text(encoding="utf-8"))
    match = re.search(r"struct\s+EditorFormatAdapter\s*\{(.*?)\};", clean, flags=re.DOTALL)
    if not match:
        return set()
    members: set[str] = set()
    for fn_ptr, field in ADAPTER_MEMBER_RE.findall(match.group(1)):
        name = fn_ptr or field
        if name and name != "nullptr":
            members.add(name)
    return members


def check_symbol_coverage(sdk_root: Path, feature_corpus: str, errors: list[str]) -> None:
    funcs, structs = collect_header_symbols(sdk_root)
    for fn in sorted(funcs):
        if not is_internal_dismember_helper(fn) and fn not in feature_corpus:
            errors.append(f"Public SDK function not documented in docs/features/*.md: {fn}")
    for st in sorted(structs):
        if st not in feature_corpus:
            errors.append(f"Public SDK struct/class not documented in docs/features/*.md: {st}")
    for member in sorted(collect_editor_adapter_members(sdk_root)):
        if member not in feature_corpus:
            errors.append(
                f"EditorFormatAdapter member not documented in docs/features/*.md: {member}"
            )


def collect_all_known_sdk_callable_names(sdk_root: Path) -> set[str]:
    known, _ = collect_header_symbols(sdk_root)
    for hdr in sorted((sdk_root / "editor").glob("*.h")):
        clean = strip_c_comments(hdr.read_text(encoding="utf-8"))
        for match in SDK_SYMBOL_RE.finditer(clean):
            known.add(match.group(1))
    for hdr in sorted((sdk_root / "Include" / "qray").glob("*.h")):
        clean = strip_c_comments(hdr.read_text(encoding="utf-8"))
        for match in SDK_SYMBOL_RE.finditer(clean):
            known.add(match.group(1))
    return known


def check_no_hallucinations_or_brace_shorthands(
    sdk_root: Path, feature_files: list[Path], errors: list[str]
) -> None:
    known_symbols = collect_all_known_sdk_callable_names(sdk_root)
    brace_shorthand_re = re.compile(r"`[^`\n]*[A-Za-z0-9_/]\{[A-Za-z0-9_, ]+\}[^`\n]*`")
    call_re = re.compile(r"\b(qr[A-Z][A-Za-z0-9_]*|qray[A-Z][A-Za-z0-9_]*|QR_[A-Za-z0-9_]+)\s*\(")
    for path in feature_files:
        text = path.read_text(encoding="utf-8")
        for bad in FORBIDDEN_SUBSTRINGS:
            if bad in text:
                errors.append(f"{path.name}: contains forbidden/hallucinated reference '{bad}'")
        for match in brace_shorthand_re.finditer(text):
            errors.append(f"{path.name}: contains brace-compressed code shorthand {match.group(0)}")
        for match in call_re.finditer(text):
            sym = match.group(1)
            if not sym.isupper() and sym not in known_symbols:
                errors.append(f"{path.name}: references unknown SDK function '{sym}('")


def extract_section_ids(section_text: str) -> list[str]:
    return re.findall(r"^\|\s*`([A-Z]+-\d+)`\s*\|", section_text, flags=re.MULTILINE)


def check_single_checklist_structure(path: Path, errors: list[str]) -> list[str]:
    text = path.read_text(encoding="utf-8")
    headings = [int(n) for n in re.findall(r"^##\s+(\d+)\.\s+", text, flags=re.MULTILINE)]
    if headings != [1, 2, 3, 4, 5, 6, 7]:
        errors.append(f"{path.name}: expected headings [1..7], got {headings}")
        return []
    parts = re.split(r"^##\s+\d+\.\s+.*$", text, flags=re.MULTILINE)
    matrix_ids = extract_section_ids(parts[3])
    audit_ids = extract_section_ids(parts[7])
    if not matrix_ids:
        errors.append(f"{path.name}: Section 3 contains no feature IDs")
    if matrix_ids != audit_ids:
        errors.append(f"{path.name}: Section 3 IDs {matrix_ids} != Section 7 Audit IDs {audit_ids}")
    return matrix_ids


def check_checklists_and_scorecard(
    sdk_root: Path, feature_files: list[Path], errors: list[str]
) -> None:
    total_ids = 0
    scorecard = (sdk_root / "docs" / "host-feature-matrix.md").read_text(encoding="utf-8")
    for path in feature_files:
        ids = check_single_checklist_structure(path, errors)
        total_ids += len(ids)
        if path.name not in scorecard:
            errors.append(f"host-feature-matrix.md: missing checklist entry for {path.name}")
    expected_total = f"| **Total** | **All {len(feature_files)} Checklists** | **{total_ids}** |"
    if expected_total not in scorecard:
        errors.append(f"host-feature-matrix.md: missing exact total row '{expected_total}'")


def check_markdown_links(sdk_root: Path, errors: list[str]) -> None:
    md_files = sorted((sdk_root / "docs").rglob("*.md"))
    for root_doc in ("README.md", "AGENTS.md"):
        candidate = sdk_root / root_doc
        if candidate.is_file():
            md_files.append(candidate)
    link_re = re.compile(r"\[[^\]]+\]\(([^)#]+)(?:#[^)]+)?\)")
    for md in md_files:
        no_fences = re.sub(r"```.*?```", "", md.read_text(encoding="utf-8"), flags=re.DOTALL)
        for target in link_re.findall(no_fences):
            if "://" in target or target.startswith("mailto:"):
                continue
            resolved = (md.parent / target).resolve()
            if not resolved.exists():
                rel_md = md.relative_to(sdk_root)
                errors.append(f"{rel_md}: broken relative link '{target}'")


def check_cmake_install_rules(sdk_root: Path, errors: list[str]) -> None:
    cmake_text = (sdk_root / "CMakeLists.txt").read_text(encoding="utf-8")
    for hdr in sorted((sdk_root / "Include" / "qray").glob("*.h")):
        rel = f"Include/qray/{hdr.name}"
        if rel not in cmake_text:
            errors.append(f"CMakeLists.txt install rules missing public header: {rel}")
    for doc in sorted((sdk_root / "docs").glob("*.md")):
        rel = f"docs/{doc.name}"
        if rel not in cmake_text:
            errors.append(f"CMakeLists.txt install rules missing top-level doc: {rel}")
    if "docs/features" not in cmake_text:
        errors.append("CMakeLists.txt install rules missing directory: docs/features")


def validate_sdk_docs(sdk_root: Path) -> list[str]:
    errors: list[str] = []
    feature_dir = sdk_root / "docs" / "features"
    feature_files = sorted(feature_dir.glob("*.md"))
    if len(feature_files) < 12:
        errors.append(
            f"Expected at least 12 checklists in docs/features/, found {len(feature_files)}"
        )
        return errors
    corpus = "\n".join(p.read_text(encoding="utf-8") for p in feature_files)
    check_symbol_coverage(sdk_root, corpus, errors)
    check_no_hallucinations_or_brace_shorthands(sdk_root, feature_files, errors)
    check_checklists_and_scorecard(sdk_root, feature_files, errors)
    check_markdown_links(sdk_root, errors)
    check_cmake_install_rules(sdk_root, errors)
    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--sdk-root",
        type=Path,
        default=Path(__file__).resolve().parent.parent,
        help="Path to QuakeRaySDK root directory",
    )
    args = parser.parse_args()
    errors = validate_sdk_docs(args.sdk_root.resolve())
    if errors:
        for err in errors:
            print(f"ERROR: {err}", file=sys.stderr)
        print(f"Documentation completeness check FAILED ({len(errors)} issue(s)).", file=sys.stderr)
        return 1
    print("Documentation completeness check PASSED (100% public SDK symbol & checklist coverage).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
