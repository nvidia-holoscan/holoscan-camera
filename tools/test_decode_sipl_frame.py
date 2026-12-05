# SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0

"""Known-color and file-level tests for the frame saver's packed-YUV decoder."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

try:
    import cv2
    import numpy as np
except ImportError:
    print("Packed-YUV decoder tests require numpy and opencv-python", file=sys.stderr)
    sys.exit(77)

from tools.decode_sipl_frame import decode_packed_yuv422, extract_nv12_luma


class PackedYuvDecoderTest(unittest.TestCase):
    def variants(self, y0, u, y1, v):
        return {"UYVY": bytes((u, y0, v, y1)), "YUYV": bytes((y0, u, y1, v))}

    def test_black_and_white_in_both_orders(self):
        for encoding, data in self.variants(16, 128, 235, 128).items():
            with self.subTest(encoding=encoding):
                bgr = decode_packed_yuv422(data, 2, 1, encoding)
                np.testing.assert_array_equal(bgr, [[[0, 0, 0], [255, 255, 255]]])

    def test_red_and_blue_catch_chroma_or_channel_swaps(self):
        for y, u, v, expected in (
            (82, 90, 240, [0, 0, 255]),
            (41, 240, 110, [255, 0, 0]),
        ):
            for encoding, data in self.variants(y, u, y, v).items():
                with self.subTest(encoding=encoding, expected=expected):
                    bgr = decode_packed_yuv422(data, 2, 1, encoding)
                    np.testing.assert_allclose(bgr[0], [expected, expected], atol=2)

    def test_mono_preserves_luma_and_row_order(self):
        for encoding, first in self.variants(17, 90, 38, 240).items():
            second = self.variants(80, 128, 99, 128)[encoding]
            bgr = decode_packed_yuv422(first + second, 2, 2, encoding, mono=True)
            np.testing.assert_array_equal(bgr[:, :, 0], [[17, 38], [80, 99]])
            np.testing.assert_array_equal(bgr[:, :, 0], bgr[:, :, 2])

    def test_odd_width_consumes_a_complete_last_pair(self):
        for encoding, pair in self.variants(16, 128, 235, 128).items():
            bgr = decode_packed_yuv422(pair + pair, 3, 1, encoding)
            np.testing.assert_array_equal(
                bgr, [[[0, 0, 0], [255, 255, 255], [0, 0, 0]]]
            )

    def test_rejects_truncated_extra_padded_and_invalid_inputs(self):
        for data in (b"", bytes(3), bytes(5), bytes(8)):
            with self.assertRaises(ValueError):
                decode_packed_yuv422(data, 2, 1, "UYVY")
        for width, height in ((0, 1), (-1, 1), (2, 0)):
            with self.assertRaises(ValueError):
                decode_packed_yuv422(bytes(4), width, height, "YUYV")
        with self.assertRaises(ValueError):
            decode_packed_yuv422(bytes(4), 2, 1, "NV12")

    def test_saver_sidecar_to_png_for_both_orders(self):
        script = Path(__file__).with_name("decode_sipl_frame.py")
        with tempfile.TemporaryDirectory() as directory:
            for encoding, data in self.variants(16, 128, 235, 128).items():
                base = Path(directory) / encoding
                base.with_suffix(".raw").write_bytes(data)
                base.with_suffix(".txt").write_text(
                    f"encoding={encoding}\nwidth=2\nheight=1\nbytes=4\n"
                )
                result = subprocess.run(
                    [sys.executable, str(script), str(base)],
                    capture_output=True,
                    text=True,
                )
                self.assertEqual(result.returncode, 0, result.stderr)
                image = cv2.imread(str(base.with_suffix(".png")))
                np.testing.assert_array_equal(image, [[[0, 0, 0], [255, 255, 255]]])
                base.with_suffix(".raw").write_bytes(data[:-1])
                result = subprocess.run(
                    [sys.executable, str(script), str(base)],
                    capture_output=True,
                    text=True,
                )
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("expected 4", result.stderr)

    def test_nv12_luma_path_is_unchanged(self):
        np.testing.assert_array_equal(
            extract_nv12_luma(bytes([16, 235, 40, 80, 128, 128]), 2, 2, 2),
            [[16, 235], [40, 80]],
        )


if __name__ == "__main__":
    unittest.main()
