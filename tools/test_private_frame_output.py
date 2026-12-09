# SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0

"""Exercise frame-output filesystem protections without camera hardware or the SDK."""

from pathlib import Path
import stat
import subprocess
import tempfile
import unittest


class PrivateFrameOutputTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.build.cleanup)
        directory = Path(cls.build.name)
        source = directory / "check.cpp"
        source.write_text(
            '#include "private_output_directory.hpp"\n'
            "#include <exception>\n"
            "#include <iostream>\n"
            "int main(int argc, char** argv) {\n"
            "  if (argc != 2) return 2;\n"
            "  try { holoscan::camera::prepare_private_output_directory(argv[1]); }\n"
            "  catch (const std::exception& e) { std::cerr << e.what(); return 1; }\n"
            "}\n"
        )
        cls.binary = directory / "check"
        include = (
            Path(__file__).resolve().parents[1] / "applications/sipl_frame_saver/cpp"
        )
        subprocess.run(
            [
                "c++",
                "-std=c++20",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I",
                str(include),
                str(source),
                "-o",
                str(cls.binary),
            ],
            check=True,
        )

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)

    def prepare(self, path, mask=0):
        return subprocess.run(
            [str(self.binary), str(path)],
            capture_output=True,
            text=True,
            umask=mask,
            check=False,
        )

    def test_new_directory_is_private_even_with_permissive_umask(self):
        path = self.root / "frames"
        result = self.prepare(path)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o700)

    def test_nested_output_directory(self):
        path = self.root / "nested" / "frames"
        result = self.prepare(path, mask=0o022)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o700)

    def test_existing_private_directory_is_reusable(self):
        path = self.root / "frames"
        path.mkdir(mode=0o700)
        (path / "existing.raw").write_bytes(b"preserve")
        result = self.prepare(path)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((path / "existing.raw").read_bytes(), b"preserve")

    def test_shared_directory_is_rejected_without_chmod(self):
        path = self.root / "frames"
        path.mkdir()
        path.chmod(0o755)
        result = self.prepare(path)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("private", result.stderr)
        self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o755)

    def test_symlink_is_rejected_even_with_trailing_slash(self):
        target = self.root / "target"
        target.mkdir(mode=0o700)
        path = self.root / "frames"
        path.symlink_to(target, target_is_directory=True)
        for name in (str(path), str(path) + "/"):
            with self.subTest(path=name):
                self.assertNotEqual(self.prepare(name).returncode, 0)
        self.assertEqual(list(target.iterdir()), [])

    def test_regular_file_is_rejected(self):
        path = self.root / "frames"
        path.write_bytes(b"preserve")
        self.assertNotEqual(self.prepare(path).returncode, 0)
        self.assertEqual(path.read_bytes(), b"preserve")


if __name__ == "__main__":
    unittest.main()
