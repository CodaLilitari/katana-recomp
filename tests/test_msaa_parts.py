"""How much rounding is allowed when the live GL test resolves a frame in two parts."""

from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import test_play


class PartComparison(unittest.TestCase):
    def test_only_a_few_pixels_at_one_step_in_the_windows_msaa_case(self):
        black = bytes(6000)
        one = b"\1\1\1" + black[3:]
        with patch.object(sys, "platform", "win32"):
            self.assertTrue(test_play.same_part(black, black, True))
            self.assertTrue(test_play.same_part(one, black, True))
            self.assertFalse(test_play.same_part(b"\1\0\0\1" + black[4:], black, True))
            self.assertFalse(test_play.same_part(b"\2" + black[1:], black, True))
            self.assertFalse(test_play.same_part(one, black, False))
            self.assertFalse(test_play.same_part(one, black[:-1], True))
        with patch.object(sys, "platform", "linux"):
            self.assertFalse(test_play.same_part(one, black, True))
