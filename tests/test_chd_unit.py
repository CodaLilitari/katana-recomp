"""Unit tests for tools/chd.py that need no disc image. Run: python -m unittest discover tests"""

import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))

from chd import _BitReader, _Huffman, crc16, ecc_generate  # noqa: E402


class Crc16(unittest.TestCase):
    def test_check_value(self):
        # CRC-16/CCITT-FALSE check value
        self.assertEqual(crc16(b"123456789"), 0x29B1)


class Bits(unittest.TestCase):
    def test_msb_first(self):
        b = _BitReader(bytes([0b10110000, 0xFF]))
        self.assertEqual(b.read(1), 1)
        self.assertEqual(b.read(3), 0b011)
        self.assertEqual(b.read(8), 0b00001111)
        self.assertEqual(b.read(8), 0b11110000)  # past the end reads zeros

    def test_huffman_flat_tree(self):
        # 16 codes of 4 bits each, written as RLE: 4, then escape 1 + value 4 + repeat 12 (15 - 3)
        bits = "0100" + "0001" + "0100" + "1100"
        data = int(bits, 2).to_bytes(2, "big") + bytes([0x01, 0x23])
        r = _BitReader(data)
        h = _Huffman(16, 8)
        h.import_tree_rle(r)
        self.assertEqual([h.decode(r) for _ in range(4)], [0, 1, 2, 3])


class Ecc(unittest.TestCase):
    def test_zero_sector_has_zero_parity(self):
        sector = bytearray(2352)
        ecc_generate(sector)
        self.assertEqual(bytes(sector[2076:]), bytes(276))


if __name__ == "__main__":
    unittest.main()
