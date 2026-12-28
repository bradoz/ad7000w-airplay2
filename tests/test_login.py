import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "linux"))
import shadow
import sshkey


class LoginTests(unittest.TestCase):
    def test_password_known_answers(self):      # from Drepper's description
        self.assertEqual(shadow.sha512_crypt("Hello world!", "saltstring"), "$6$saltstring$svn8UoSVapNtMuq1ukKS4tPQd8iKwSMHWjl/O817G3uBnIFNjnQJ"
                         "uesI68u4OTLiBFdcbYEdFCoEOfaS35inz1")

    @unittest.skipUnless(shutil.which("openssl"), "no openssl")
    def test_password_like_openssl(self):
        for word in ("Hello world!", "a", "12345678", "ünicode wörd", "x" * 63, "y" * 64, "z" * 65, "w" * 130):
            r = subprocess.run(["openssl", "passwd", "-6", "-salt", "abcdefgh", "-stdin"], input=word.encode() + b"\n", capture_output=True)
            self.assertEqual(r.stdout.decode().strip(), shadow.sha512_crypt(word, "abcdefgh"))

    def test_key_known_answer(self):            # RFC 8032, test 1
        seed = bytes.fromhex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60")
        self.assertEqual(sshkey.public(seed).hex(), "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a")
        self.assertEqual(sshkey.dropbear(sshkey.new(seed)[0])[-64:], seed + sshkey.public(seed))

    @unittest.skipUnless(shutil.which("ssh-keygen"), "no ssh-keygen")
    def test_key_file_is_read_by_openssh(self):
        with tempfile.TemporaryDirectory() as d:
            for _ in range(3):
                private, line = sshkey.new()
                f = Path(d) / "key"
                f.write_text(private, newline="\n")
                os.chmod(f, 0o600)
                r = subprocess.run(["ssh-keygen", "-y", "-f", str(f)], capture_output=True, stdin=subprocess.DEVNULL)
                self.assertEqual(r.stdout.decode().split()[:2], line.split(), r.stderr)
                os.chmod(f, 0o600), f.unlink()


if __name__ == "__main__":
    unittest.main()
