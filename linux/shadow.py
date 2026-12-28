"""The password hash of /etc/shadow ("$6$", SHA-512), for computers without openssl. Method: Ulrich Drepper's public
description, https://www.akkadia.org/drepper/SHA-crypt.txt"""
import hashlib
import secrets

LETTERS = "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"


def sha512_crypt(password, salt=None):
    salt = salt or "".join(secrets.choice(LETTERS) for _ in range(16))
    p, s, n = password.encode(), salt.encode(), len(password.encode())
    sha = lambda b: hashlib.sha512(b).digest()  # noqa: E731
    fill = lambda b, size: (b * (size // len(b) + 1))[:size]  # noqa: E731
    b = sha(p + s + p)
    text = p + s + fill(b, n)
    bits = n
    while bits:
        text += b if bits & 1 else p
        bits >>= 1
    a = sha(text)
    pp = fill(sha(p * n), n)
    ss = fill(sha(s * (16 + a[0])), len(s))
    for i in range(5000):
        a = sha((pp if i & 1 else a) + (ss if i % 3 else b"") + (pp if i % 7 else b"") + (a if i & 1 else pp))
    out, x, y, z = "", 0, 21, 42
    for _ in range(21):
        v = a[x] << 16 | a[y] << 8 | a[z]
        out += "".join(LETTERS[v >> 6 * k & 63] for k in range(4))
        x, y, z = y + 1, z + 1, x + 1
    out += LETTERS[a[63] & 63] + LETTERS[a[63] >> 6]
    return f"$6${salt}${out}"
