#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0
"""Validate metadata.json files against Holoscan CLI JSON schemas."""

import json
import os
import sys
from pathlib import Path

_EXCLUDE_DIRS = {".git", "install", ".local", ".cache", "_CPack_Packages"}


def _is_excluded_dir(name: str) -> bool:
    return name in _EXCLUDE_DIRS or name == "build" or name.startswith("build-")


def iter_metadata_files(repo_root: Path):
    """Yield repository metadata files outside generated directories."""
    for dirpath, dirnames, filenames in os.walk(repo_root):
        dirnames[:] = [
            directory for directory in dirnames if not _is_excluded_dir(directory)
        ]
        if "metadata.json" in filenames:
            yield Path(dirpath) / "metadata.json"


def _languages(entry):
    language = entry.get("language", [])
    return [language] if isinstance(language, str) else language


def find_undeclared_languages(repo_root: Path):
    """Return (operator metadata path, language) pairs absent from the module."""
    module = json.loads((repo_root / "metadata.json").read_text(encoding="utf-8"))
    declared = set(_languages(module.get("module", {})))
    missing = []
    for path in sorted((repo_root / "operators").glob("*/metadata.json")):
        operator = json.loads(path.read_text(encoding="utf-8")).get("operator", {})
        missing.extend(
            (path.relative_to(repo_root), language)
            for language in _languages(operator)
            if language not in declared
        )
    return missing


def main():
    """Validate every metadata file, returning a nonzero status on failure."""
    try:
        from holoscan_cli.metadata.metadata_validator import validate_json
    except ImportError as import_error:
        print(
            f"error: {sys.executable} cannot import the Holoscan CLI "
            f"metadata validator: {import_error}",
            file=sys.stderr,
        )
        return 1

    repo_root = Path(__file__).resolve().parents[1]
    failed = False
    for path in sorted(iter_metadata_files(repo_root)):
        relative_path = path.relative_to(repo_root)
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
        except json.JSONDecodeError as error:
            print(f"{relative_path}: invalid JSON — {error}", file=sys.stderr)
            failed = True
            continue

        ok, message = validate_json(data, path.parent)
        if ok:
            print(f"{relative_path}: ok")
        else:
            print(f"{relative_path}: {message}", file=sys.stderr)
            failed = True
    if not failed:
        for operator_path, language in find_undeclared_languages(repo_root):
            print(
                f"metadata.json: module.language lacks {language!r}, "
                f"declared by {operator_path}",
                file=sys.stderr,
            )
            failed = True
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
