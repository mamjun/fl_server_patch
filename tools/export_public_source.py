#!/usr/bin/env python3
"""Copy a source-only publication candidate without internal files or Git history."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil


ROOT = Path(__file__).resolve().parents[1]
FILES = (
    ".gitattributes", ".gitignore", "CMakeLists.txt", "README.md", "LICENSE",
    "THIRD_PARTY_NOTICES.md", "fl_server_patch.conf", "fl_server_patch_cpu.conf",
    "fl_server_patch.schema.json",
    "docs/DEVELOPMENT.md", "tools/cpu_affinity_ctl.py", "tools/export_public_source.py",
    "deploy/configure_patch.sh", "deploy/dontstarve_dedicated_server_nullrenderer_x64_luajit",
)
# Explicit file types keep dumps, logs, binaries and Python caches out of the tree.
DIRECTORIES = {
    "src": {".cpp", ".hpp", ".lua", ".cmake", ".in"},
    "tools/lua": {".py"},
}


def collect() -> list[Path]:
    paths = [Path(name) for name in FILES]
    for directory, suffixes in DIRECTORIES.items():
        # These source directories are intentionally flat. New subdirectories
        # need an explicit scope decision before becoming public.
        paths.extend(path.relative_to(ROOT) for path in sorted((ROOT / directory).iterdir())
                     if path.suffix in suffixes)
    for relative in paths:
        source = ROOT / relative
        if source.is_symlink() or not source.is_file() or not source.resolve().is_relative_to(ROOT):
            raise ValueError(f"Expected a regular source file inside the project: {relative}")
    return paths


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path,
                        help="New destination directory; existing directories are never overwritten")
    args = parser.parse_args()
    destination = args.output.resolve()
    if destination == ROOT or destination in ROOT.parents:
        parser.error("Output must not be the project root or its parent")
    try:
        paths = collect()
        destination.mkdir(parents=True, exist_ok=False)
        total = 0
        for relative in paths:
            source = ROOT / relative
            target = destination / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)
            # Linux deployment scripts must remain usable from a Windows export.
            # Normalize script line endings without touching embedded Lua/C++ data.
            if relative.suffix == ".sh" or relative.name == "dontstarve_dedicated_server_nullrenderer_x64_luajit":
                target.write_bytes(target.read_bytes().replace(b"\r\n", b"\n"))
                os.chmod(target, 0o755)
            total += target.stat().st_size
    except (OSError, ValueError) as exc:
        parser.exit(1, f"Export failed: {exc}\n")
    print(f"Exported {len(paths)} files ({total / 1048576:.2f} MiB) to {destination}")
    print("Publication candidate only: review THIRD_PARTY_NOTICES.md before publishing.")


if __name__ == "__main__":
    main()
