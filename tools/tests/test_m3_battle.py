import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import m3_battle  # noqa: E402


class BattleRouteTests(unittest.TestCase):
    def test_psel_events_open_the_route(self):
        events = m3_battle.battle_events(6000)
        self.assertEqual(events[:3], list(m3_battle.PSEL_EVENTS))
        self.assertEqual(events[0][1] + 1 < events[1][0], True)
        self.assertTrue(any(e[2] == 64 and e[0] == 60 for e in events))

    def test_events_are_clamped_and_canonical(self):
        for frames in (10, 14, 155, 600, 6000):
            events = m3_battle.battle_events(frames)
            self.assertTrue(events)
            previous_last = 0
            for first, last, mask in events:
                self.assertGreaterEqual(first, 1)
                self.assertGreaterEqual(first, previous_last + 1)
                self.assertLessEqual(first, last)
                self.assertLessEqual(last, frames)
                self.assertIn(mask, (2, 64, 128))
                previous_last = last

    def test_encoding_matches_runtime_format(self):
        self.assertEqual(m3_battle.encode_events([(10, 14, 2), (60, 100, 64)]), "10 14 2,60 100 64")

    def test_left_character_select_detection(self):
        static = [(1, "aaaa"), (2, "aaaa"), (3, "aaaa")]
        moved = [(1, "aaaa"), (2, "bbbb"), (3, "cccc")]
        self.assertFalse(m3_battle.left_character_select(static))
        self.assertTrue(m3_battle.left_character_select(moved))
        self.assertFalse(m3_battle.left_character_select([(1, "aaaa")]))


if __name__ == "__main__":
    unittest.main()
