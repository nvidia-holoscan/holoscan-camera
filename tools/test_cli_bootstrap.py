# SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0

"""Check wrapper interpreter selection without installing packages or a CLI."""

import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]


class CliBootstrapTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.log = self.root / "calls.jsonl"
        self.wrapper = self.root / "holoscan_camera"
        # Isolate host/container detection so fallback coverage also runs in
        # root-owned CI containers. All interpreter-selection code is unchanged.
        source = re.sub(
            r"(?ms)^_is_container\(\) \{\n.*?^\}",
            "_is_container() { return 1; }",
            (ROOT / "holoscan_camera").read_text(),
            count=1,
        )
        self.wrapper.write_text(source)
        self.env = {
            "HOME": str(self.root),
            "PATH": os.environ["PATH"],
            "BOOTSTRAP_LOG": str(self.log),
        }
        self.managed = self.interpreter("managed")
        self.env["HOLOSCAN_CLI_VENV"] = str(self.managed.parent.parent)

    def interpreter(self, name, version="3.12.3"):
        executable = self.root / name / "bin/python"
        executable.parent.mkdir(parents=True)
        executable.write_text(
            f"#!{sys.executable}\n"
            "import json, os, sys\n"
            "args = sys.argv[1:]\n"
            "with open(os.environ['BOOTSTRAP_LOG'], 'a') as stream:\n"
            "    stream.write(json.dumps({'executable': sys.argv[0], 'args': args}) + '\\n')\n"
            "if args[0] == '-c':\n"
            f"    print({version!r})\n"
            f"    sys.exit(0 if tuple(map(int, {version!r}.split('.'))) >= (3, 11) else 1)\n"
            "if args[:2] == ['-m', 'pip']:\n"
            "    sys.exit(0)\n"
            "if args[:2] == ['-m', 'holoscan_cli']:\n"
            "    print(json.dumps({'selected': os.environ['HOLOSCAN_CLI_PYTHON_BIN'],\n"
            "                      'path_first': os.environ['PATH'].split(os.pathsep)[0],\n"
            "                      'args': args[2:]}))\n"
            "    sys.exit(0)\n"
            "sys.exit('Unexpected interpreter command: ' + repr(args))\n"
        )
        executable.chmod(0o755)
        return executable

    def run_wrapper(self):
        return subprocess.run(
            ["bash", str(self.wrapper), "version"],
            env=self.env,
            capture_output=True,
            text=True,
            check=False,
        )

    def assert_selected(self, executable):
        result = self.run_wrapper()
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual(report["selected"], str(executable))
        self.assertEqual(report["path_first"], str(executable.parent))
        self.assertEqual(report["args"], ["version"])
        calls = [json.loads(line) for line in self.log.read_text().splitlines()]
        self.assertTrue(all(call["executable"] == str(executable) for call in calls))
        self.assertTrue(
            any(call["args"][:3] == ["-m", "pip", "install"] for call in calls)
        )

    def test_conda_environment_overrides_managed_venv(self):
        conda = self.interpreter("conda env")
        self.env["CONDA_PREFIX"] = str(conda.parent.parent)
        self.assert_selected(conda)

    def test_explicit_interpreter_overrides_both_environment_types(self):
        explicit = self.interpreter("explicit")
        self.env.update(
            HOLOSCAN_CLI_PYTHON_BIN=str(explicit),
            VIRTUAL_ENV=str(self.root / "virtual"),
            CONDA_PREFIX=str(self.root / "conda"),
        )
        self.assert_selected(explicit)

    def test_standard_venv_overrides_conda(self):
        virtual = self.interpreter("virtual")
        self.env.update(
            VIRTUAL_ENV=str(virtual.parent.parent),
            CONDA_PREFIX=str(self.root / "conda"),
        )
        self.assert_selected(virtual)

    def test_standard_venv_without_conda(self):
        virtual = self.interpreter("virtual")
        self.env["VIRTUAL_ENV"] = str(virtual.parent.parent)
        self.assert_selected(virtual)

    def test_no_active_environment_uses_managed_venv(self):
        self.assert_selected(self.managed)

    def test_missing_conda_interpreter_does_not_fall_back(self):
        self.env["CONDA_PREFIX"] = str(self.root / "missing")
        result = self.run_wrapper()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(str(self.root / "missing/bin/python"), result.stderr)
        self.assertFalse(self.log.exists())

    def test_old_conda_interpreter_does_not_fall_back_or_install(self):
        conda = self.interpreter("conda", version="3.10.12")
        self.env["CONDA_PREFIX"] = str(conda.parent.parent)
        result = self.run_wrapper()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(str(conda), result.stderr)
        calls = [json.loads(line) for line in self.log.read_text().splitlines()]
        self.assertEqual(len(calls), 1)
        self.assertEqual(calls[0]["executable"], str(conda))
        self.assertEqual(calls[0]["args"][0], "-c")


if __name__ == "__main__":
    unittest.main()
