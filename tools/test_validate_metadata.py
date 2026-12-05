# SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0
"""Module metadata declares every language its operators provide."""

import json
import tempfile
import unittest
from pathlib import Path

from tools.validate_metadata import find_undeclared_languages


class UndeclaredLanguagesTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def write(self, relative_path, kind, language):
        path = self.root / relative_path
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps({kind: {"language": language}}))

    def test_reports_operator_language_missing_from_module(self):
        self.write("metadata.json", "module", ["C++"])
        self.write("operators/a_op/metadata.json", "operator", ["C++", "Python"])
        self.write("operators/b_op/metadata.json", "operator", "C++")
        self.assertEqual(
            find_undeclared_languages(self.root),
            [(Path("operators/a_op/metadata.json"), "Python")],
        )

    def test_accepts_module_declaring_all_operator_languages(self):
        self.write("metadata.json", "module", ["C++", "Python"])
        self.write("operators/a_op/metadata.json", "operator", ["C++", "Python"])
        self.assertEqual(find_undeclared_languages(self.root), [])

    def test_repository_metadata_is_consistent(self):
        repo_root = Path(__file__).resolve().parents[1]
        self.assertEqual(find_undeclared_languages(repo_root), [])


if __name__ == "__main__":
    unittest.main()
