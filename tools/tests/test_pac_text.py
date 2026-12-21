import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from i18n import extract_pac as pac


class ScriptTests(unittest.TestCase):
    def test_compressed_record(self):
        # 0x80 -> two zero bytes; dictionary skips 128, then 127.
        packed = bytes.fromhex('ff0000fe 0007 808000048000cb')
        self.assertEqual(pac.unpack(len(packed).to_bytes(3, 'big') + packed),
                         bytes.fromhex('000000000004000000cb'))

    def test_glyphs_and_commands(self):
        self.assertEqual(pac.text([6, 100, 203, 0, 286, 1, 371]), 'あ\nア\n\n亜')

    def test_reference_ignores_voice_argument(self):
        self.assertEqual(pac.reference([6, 600, 150, 151]), 'AB')
        self.assertIsNone(pac.reference([6, 600, 150, 203]))

    def test_private_fields_removed(self):
        source = dict(id='test', speaker='name', original_jp='source', ref_en='reference')
        row = pac.public_table({'entries': [source]})['entries'][0]
        self.assertEqual(row, dict(id='test', speaker=None, original_jp=None, ref_en=None))
        self.assertEqual(source['speaker'], 'name')

    def test_invalid_length(self):
        with self.assertRaises(ValueError):
            pac.unpack(b'\x00\x00\x05\xff')
