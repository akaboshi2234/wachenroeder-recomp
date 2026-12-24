import contextlib
import io
import sys
import unittest
from argparse import Namespace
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

    def test_psel_static_requires_constant_vram_and_two_master_states(self):
        rows = [(47602 + i, {"master": "m1" if i % 2 else "m2", "vram": "v1"}) for i in range(30)]
        self.assertTrue(m3_battle.psel_static(rows))
        moving = [(47602 + i, {"master": f"m{i}", "vram": "v1"}) for i in range(30)]
        self.assertFalse(m3_battle.psel_static(moving))
        self.assertFalse(m3_battle.psel_static(rows[:4]))

    def test_reached_battle_uses_vram_not_master_alone(self):
        static_psel = [(47602 + i, {"master": "m1" if i % 2 else "m2", "vram": "19763d"}) for i in range(60)]
        self.assertFalse(m3_battle.reached_battle(static_psel))
        rows = [(47602 + i, {"master": f"m{i}", "vram": "19763d"}) for i in range(10)]
        rows += [(48000 + i, {"master": f"b{i}", "vram": f"v{i}"}) for i in range(30)]
        self.assertTrue(m3_battle.reached_battle(rows))
        # Leaving the selection image into one frozen frame is not the animated map.
        frozen = rows[:10] + [(48000 + i, {"master": "same", "vram": "deadbeef"}) for i in range(30)]
        self.assertFalse(m3_battle.reached_battle(frozen))

    def test_stale_save_hint_mentions_fresh_slot_or_replay(self):
        message = m3_battle.stale_save_message("error: slot missing, damaged or incompatible\n")
        self.assertIsNotNone(message)
        self.assertIn("make-psel-save", message)
        self.assertIn("--save-slot 2", message)
        self.assertIsNone(m3_battle.stale_save_message("error: disc not found\n"))

    def test_make_psel_events_match_replay_cadence(self):
        import m3_replay

        self.assertEqual(m3_battle.PSEL_REPLAY_FRAMES, 47600)
        events = m3_battle.make_psel_events()
        self.assertEqual(events, m3_replay.replay_events(47600))
        self.assertEqual(events[0][0], 460)
        self.assertEqual(events[-1][0], 47600)

    def test_make_psel_save_rejects_short_replay_before_running(self):
        args = Namespace(frames=100, make_psel_save=Path("/tmp/does-not-matter"), root=Path("."))
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            rc = m3_battle.make_psel_save(args, Path("/bin/false"), Path("/bin/false"))
        self.assertEqual(rc, 1)
        self.assertIn("47600", stderr.getvalue())


if __name__ == "__main__":
    unittest.main()
