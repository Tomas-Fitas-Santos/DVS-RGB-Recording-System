import io
import sys
import unittest
from pathlib import Path
import tempfile

import numpy as np
import cv2

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import accumulate_polarities as ap


def packet(rows):
    return np.array(rows, dtype=[("t", "u8"), ("x", "u2"), ("y", "u2"), ("on", "?")])


class AccumulationTests(unittest.TestCase):
    def test_exact_windows_and_last_polarity(self):
        packets = [
            packet([(9, 0, 0, True), (10, 1, 0, True), (11, 0, 1, True)]),
            packet([(12, 1, 0, False), (20, 1, 1, True), (21, 0, 0, False),
                    (30, 0, 0, True)]),
        ]
        results = list(ap.accumulate(packets, [(10, 20, (0, 1)), (20, 22, (1, 2)),
                                               (40, 50, (2, 3))], 2, 2))
        _, image, on, off = results[0]
        self.assertEqual((on, off), (2, 1))
        np.testing.assert_array_equal(image[0, 1], ap.OFF)
        np.testing.assert_array_equal(image[1, 0], ap.ON)
        np.testing.assert_array_equal(image[0, 0], (0, 0, 0))
        _, image, on, off = results[1]
        self.assertEqual((on, off), (1, 1))
        np.testing.assert_array_equal(image[1, 1], ap.ON)
        np.testing.assert_array_equal(image[0, 0], ap.OFF)
        self.assertEqual(results[2][2:], (0, 0))
        self.assertFalse(results[2][1].any())

    def test_event_orientation(self):
        image = np.zeros((3, 5, 3), dtype=np.uint8)
        image[0, 1] = ap.ON
        image[2, 0] = ap.OFF
        original = image.copy()
        np.testing.assert_array_equal(ap.orient_events(image)[0, 3], ap.ON)
        np.testing.assert_array_equal(ap.orient_events(image)[2, 4], ap.OFF)
        np.testing.assert_array_equal(ap.orient_events(image, "vertical")[2, 1], ap.ON)
        np.testing.assert_array_equal(ap.orient_events(image, "both")[2, 3], ap.ON)
        np.testing.assert_array_equal(ap.orient_events(image, "none"), original)
        np.testing.assert_array_equal(image, original)

    def test_bayer_rg_color_and_offset(self):
        bayer = np.tile(np.array([[200, 80], [80, 10]], dtype=np.uint8), (3, 3))
        row = dict(width=6, height=6, bytes=36, byte_offset=5,
                   pixel_format="BayerRG8", frame_index=0)
        rgb = ap.read_rgb(io.BytesIO(b"xxxxx" + bayer.tobytes()), row, {}, True)
        np.testing.assert_array_equal(rgb[2, 2], (200, 80, 10))
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "image.png"
            ap.save_png(path, rgb)
            result = cv2.imdecode(np.fromfile(path, dtype=np.uint8), cv2.IMREAD_COLOR)
            np.testing.assert_array_equal(result[2, 2], (10, 80, 200))

    def test_pairing_guards(self):
        frames = {0: {"frame_id": "10"}, 1: {"frame_id": "11"}}
        windows = {1: {}, 2: {}}
        self.assertEqual(ap.choose_pairs(frames, windows, {}, [1]), [(1, 2)])
        with self.assertRaises(ValueError):
            ap.choose_pairs(frames, {1: {}}, {}, [1])
        with self.assertRaises(ValueError):
            ap.choose_pairs(frames, windows, {"repeated_exposure_start_edges": 1}, [1])
        self.assertEqual(ap.choose_pairs(frames, windows, {}, None, explicit=[(1, 1)]), [(1, 1)])
        with self.assertRaises(ValueError):
            ap.exposure_interval(dict(start_dvx_us=100, end_dvx_us=100,
                                      duration_us=0, window_index=1))


if __name__ == "__main__":
    unittest.main()
