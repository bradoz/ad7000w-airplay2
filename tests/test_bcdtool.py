import contextlib
import io
import os
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import bcdtool as b


def sample():
    h = bytearray(b.HEADER_LEN)
    h[:4] = b.MAGIC
    h[8:22] = b"20120415111728"
    for (_, entry), partition in zip(b.SECTIONS, (0x1000, 0x400, 0x800)):
        struct.pack_into("<I", h, entry + 16, partition)
    return b.build(bytes(h), {"app": b"CODE" * 100, "cne": b"conf" * 20,
                              "resources": b"<title>Hello</title>" * 2})


class BcdTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)
        self.image = self.dir / "in.bcd"
        self.image.write_bytes(sample())

    def run_tool(self, *args):
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            return b.main([str(a) for a in args])

    def round_trip(self, image):
        self.assertEqual(self.run_tool("unpack", image, self.dir / "u"), 0)
        self.assertEqual(self.run_tool("repack", self.dir / "u", self.dir / "out.bcd"), 0)
        self.assertEqual((self.dir / "out.bcd").read_bytes(), Path(image).read_bytes())

    def test_round_trip(self):
        self.round_trip(self.image)

    @unittest.skipUnless(os.environ.get("BCD_IMAGE"), "set BCD_IMAGE to test a real image")
    def test_real_image_round_trip(self):
        self.round_trip(os.environ["BCD_IMAGE"])

    def test_corruption_is_detected(self):
        for offset in (0x10, b.HEADER_LEN + 5):
            data = bytearray(sample())
            data[offset] ^= 1
            with self.assertRaises(b.BcdError):
                b.parse(bytes(data))

    def test_resized_resources(self):
        self.run_tool("unpack", self.image, self.dir / "u")
        res = self.dir / "u" / "resources.bin"
        res.write_bytes(res.read_bytes() + b"more")
        self.assertEqual(self.run_tool("repack", self.dir / "u", self.dir / "o"), 0)
        res.write_bytes(bytes(0x804))
        self.assertEqual(self.run_tool("repack", self.dir / "u", self.dir / "o2"), 1)

    def test_modified_app_is_refused(self):
        self.run_tool("unpack", self.image, self.dir / "u")
        (self.dir / "u" / "app.bin").write_bytes(b"EVIL" * 100)
        self.assertEqual(self.run_tool("repack", self.dir / "u", self.dir / "o"), 1)
        self.assertFalse((self.dir / "o").exists())

    def test_replace_text(self):
        out = self.dir / "o"
        self.assertEqual(self.run_tool("replace-text", self.image, out, "Hello", "Hi"), 1)
        self.assertEqual(self.run_tool("replace-text", self.image, out, "Hello", "Longer", "--all"), 1)
        self.assertEqual(self.run_tool("replace-text", self.image, out, "Hello", "Hi", "--all"), 0)
        self.assertEqual(b.parse(out.read_bytes())[1][2]["data"], b"<title>Hi   </title>" * 2)

    def test_never_overwrites(self):
        self.assertEqual(self.run_tool("replace-text", self.image, self.image, "Hello", "Hi", "--all"), 1)
        self.assertEqual(self.image.read_bytes(), sample())


if __name__ == "__main__":
    unittest.main()
