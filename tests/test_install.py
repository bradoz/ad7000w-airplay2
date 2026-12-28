"""The installer against a pretended speaker on this computer. Nothing leaves the computer, and no image of others is needed."""
import contextlib
import io
import re
import struct
import sys
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from unittest import mock
from urllib.parse import urlsplit

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import bcdtool
import install

CNE = b"\0".join([b"[START_OF_ATTR_NAME_SPACE]", b"[Networking", b"[DrvCfg", b"[WlanCfg", b"ActiveProfile", b"1", b"[Profile1", b"SSID", b"",
                  b"Security", b"NONE", b"[WPAPSK", b"Passphrase", b"", b"Cipher", b"", b"]", b"]", b"[Profile2", b"SSID", b"", b"]", b"]", b"]",
                  b"]", b"[END_OF_ATTR_NAME_SPACE]", b""])


def stock():
    h = bytearray(bcdtool.HEADER_LEN)
    h[:4] = bcdtool.MAGIC
    for (_, entry), size in zip(bcdtool.SECTIONS, (0x1000, 0x400, 0x800)):
        struct.pack_into("<I", h, entry + 16, size)
    return bcdtool.build(bytes(h), {"app": b"CODE" * 100, "cne": CNE + b"\xff" * (-len(CNE) % 4), "resources": b"page" * 9})


class Speaker(ThreadingHTTPServer):
    """Behaves like Philips' firmware and updater, as far as the installer sees them."""
    daemon_threads = True

    def __init__(self, mode="philips", model="AD7000W", network=("Home net", "pass word&amp;1", "WPAPSK"), accepts=True, burns=True):
        super().__init__(("127.0.0.1", 0), Answer)
        self.mode, self.model, self.network, self.accepts, self.burns = mode, model, network, accepts, burns
        self.away, self.armed, self.uploaded, self.written, self.prepared = 0, False, None, None, False
        threading.Thread(target=self.serve_forever, args=(0.02,), daemon=True).start()


class Answer(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def reply(self, text="", to=None):
        self.send_response(302 if to else 200)
        if to:
            self.send_header("Location", f"http://127.0.0.1{to}")
        self.end_headers()
        self.wfile.write(text.encode())

    def do_GET(self):
        s, u = self.server, urlsplit(self.path)
        if s.away:                              # restarting
            s.away -= 1
            return self.close_connection
        if u.path == "/":
            return self.reply(to="/bl_index.asp" if s.mode == "updater" else "/index.asp")
        if s.mode == "philips":
            if u.path.endswith("prepare.asp"):
                return self.reply(f"<td>Current Firmware Version:</td> <td>\n s9110.102.3710</td><td>Model Name:</td>\n<td>{s.model}</td>")
            if u.path.endswith("wireless_network_config.asp"):
                name, password, kind = s.network
                return self.reply(f'''<body onload="onLoad(\n'{kind}',\n 0,\n'AES',\n'FALSE',\n 0,\n 1\n )">
                    document.writeln('<td class="r"><input maxlength="32" type="text" class="text" name="SSID" value="{name}"></td>');
                    <td class="r"><input maxlength="32" type="text" class="text" name="SSID1" value="{name}" /></td>
                    <input id="b" type="password" class="text" name="Passphrase1" value="{password}" size="30" maxlength="63" onkeyup="x()" /></td>''')
            if u.path.endswith("PrepareFirmwareUpdateHandler"):
                s.prepared = True
                return self.reply(to="/1000/firmware_update_prepare_indication.asp")
            if u.path.endswith("indication.asp") and s.prepared:
                s.mode, s.away = "updater", 2
                return self.reply("30 seconds")
        else:
            if u.path.endswith("bl_firmware_update.asp"):
                s.armed = True
                return self.reply('<input type="file" name="appFirmware">')
            if u.path.endswith("bl_confirm_download.asp") and s.uploaded:
                return self.reply("New Firmware: " + s.uploaded[0])
            if u.path.endswith("ConfirmationHandler") and s.uploaded:
                if s.burns:
                    s.written = s.uploaded[1]
                return self.reply()
            if u.path.endswith("status.asp"):
                return self.reply("<b>100</b>% completed successfully" if s.written else "Failed")
        self.reply("?")

    def do_POST(self):
        s = self.server
        body = self.rfile.read(int(self.headers["Content-Length"]))
        name = re.search(rb'name="appFirmware"; filename="([^"]+)"', body)[1].decode()
        data = body[body.index(b"\r\n\r\n") + 4:body.rindex(b"\r\n--")]
        if s.armed and s.accepts:
            bcdtool.parse(data)
            s.uploaded = name, data
            return self.reply(to="/1000/bl_confirm_download.asp")
        self.reply(to="/1000/bl_error.asp")


class InstallTests(unittest.TestCase):
    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.dir = Path(d.name)
        (self.dir / "stock.bcd").write_bytes(stock())

    def run_original(self, speaker, answers=("yes",), secrets=()):
        self.addCleanup(speaker.server_close), self.addCleanup(speaker.shutdown)
        clock = [0.0]

        def nap(s):
            clock[0] += max(s, 0.001)
        out = io.StringIO()
        with mock.patch.object(install, "WEB", speaker.server_address[1]), mock.patch.object(install, "download", return_value=self.dir / "stock.bcd"), \
                mock.patch.object(install, "search", return_value=[]), mock.patch("builtins.input", side_effect=list(answers)), \
                mock.patch.object(install.getpass, "getpass", side_effect=list(secrets)), mock.patch.object(install.time, "sleep", nap), \
                mock.patch.object(install.time, "monotonic", lambda: clock[0]), contextlib.redirect_stdout(out):
            real = install.flash

            def flash(ip, path):            # afterwards the speaker starts Philips' firmware
                real(ip, path)
                speaker.mode = "philips"
            with mock.patch.object(install, "flash", flash):
                install.main(["--original", "--ip", "127.0.0.1", "--folder", str(self.dir / "mine")])
        return out.getvalue()

    def settings(self, image):
        _, sections = bcdtool.parse(image)
        return sections[1]["data"].rstrip(b"\xff").split(b"\0")

    def test_whole_way(self):
        s = Speaker()
        self.assertIn("Done.", self.run_original(s))
        t = self.settings(s.written)
        self.assertEqual([t[t.index(k) + 1] for k in (b"SSID", b"Security", b"Passphrase", b"Cipher")],
                         [b"Home net", b"WPAPSK", b"pass word&1", b"AES"])
        self.assertEqual(t.count(b"Home net"), 1)
        _, new = bcdtool.parse(s.written)
        _, old = bcdtool.parse(stock())
        self.assertEqual([new[0]["data"], new[2]["data"]], [old[0]["data"], old[2]["data"]])

    def test_from_the_updater(self):
        s = Speaker("updater")
        self.assertIn("be sure", self.run_original(s, ("Home net", "yes"), ("pass word&1", "typing it wrong", "pass word&1", "pass word&1")))
        self.assertIn(b"pass word&1", self.settings(s.written))

    def test_the_network_of_the_last_time(self):
        self.run_original(Speaker())
        s = Speaker("updater")
        self.run_original(s, ("y", "yes"))
        self.assertIn(b"pass word&1", self.settings(s.written))

    def stops(self, words, *a, **k):
        s = Speaker(**k)
        with self.assertRaisesRegex(install.Stop, words):
            self.run_original(s, *a)
        self.assertIsNone(s.written)
        return s

    def test_other_model(self):
        self.assertFalse(self.stops("not an AD7000W", model="DS9800W").prepared)

    def test_no_yes(self):
        self.assertFalse(self.stops("Nothing was changed", ("y",)).prepared)

    def test_other_kinds_of_wifi(self):
        for kind in ("NONE", "WEP"):
            self.assertFalse(self.stops("does not use WPA2", network=("Home net", "12345678", kind)).prepared)
        self.assertFalse(self.stops("cannot be used", network=("Home net", "", "WPAPSK")).prepared)

    def test_signs_in_the_password(self):
        s = Speaker(network=("Home", '&quot;a&lt;b" c=&gt;&#39;', "WPA2PSK"))
        self.run_original(s)
        self.assertIn(b'"a<b" c=>\'', self.settings(s.written))

    def test_refused_image(self):
        self.stops("did not accept", accepts=False)

    def test_failed_writing(self):
        self.stops("writing failed", burns=False)

    def test_wifi_rules(self):
        for name, password in (("", "12345678"), ("x" * 33, "12345678"), ("é" * 17, "12345678"), ("a\nb", "12345678"), ("a", "1234567"), ("a", "x" * 64),
                               ("a", "pässword"), ("]a", "12345678"), ("a", "[2345678")):
            self.assertTrue(install.check_wifi(name, password), (name, password))
        self.assertIsNone(install.check_wifi("é" * 16, "x" * 63))

    def test_key_from_password(self):           # the example of IEEE 802.11i
        text = install.linux_wifi("IEEE", "password")
        self.assertIn(" psk=f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e\n", text)
        self.assertIn(" ssid=49454545\n", text)
        self.assertNotIn("password", text)


if __name__ == "__main__":
    unittest.main()
