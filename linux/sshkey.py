"""The speaker's ed25519 key for SSH: make one, and turn OpenSSH's format (without passphrase) into Dropbear's."""
import base64
import hashlib
import secrets
import struct

KIND = struct.pack(">I", 11) + b"ssh-ed25519"
P = 2 ** 255 - 19
D = -121665 * pow(121666, P - 2, P) % P


def add(a, b):
    """Two points of the curve, as (X, Y, Z)."""
    (x1, y1, z1), (x2, y2, z2) = a, b
    m, xx, yy = z1 * z2 % P, x1 * x2 % P, y1 * y2 % P
    e = D * xx * yy % P
    f, g = (m * m - e) % P, (m * m + e) % P
    return m * f * ((x1 + y1) * (x2 + y2) - xx - yy) % P, m * g * (yy + xx) % P, f * g % P


def public(seed):
    h = bytearray(hashlib.sha512(seed).digest()[:32])
    h[0] &= 248
    h[31] = h[31] & 127 | 64
    n, point = int.from_bytes(h, "little"), (0, 1, 1)
    by = 4 * pow(5, P - 2, P) % P
    xx = (by * by - 1) * pow(D * by * by + 1, P - 2, P) % P
    bx = pow(xx, (P + 3) // 8, P)
    if bx * bx % P != xx:
        bx = bx * pow(2, (P - 1) // 4, P) % P
    base = (P - bx if bx & 1 else bx, by, 1)
    while n:
        if n & 1:
            point = add(point, base)
        base = add(base, base)
        n >>= 1
    z = pow(point[2], P - 2, P)
    return (point[1] * z % P | (point[0] * z % P & 1) << 255).to_bytes(32, "little")


def new(seed=None):
    """An OpenSSH private key file and its public line."""
    seed = seed or secrets.token_bytes(32)
    text = lambda b: struct.pack(">I", len(b)) + b  # noqa: E731
    pub = public(seed)
    line = KIND + text(pub)
    secret = secrets.token_bytes(4) * 2 + line + text(seed + pub) + text(b"")
    secret += bytes(range(1, 1 + -len(secret) % 8))
    raw = b"openssh-key-v1\0" + text(b"none") * 2 + text(b"") + struct.pack(">I", 1) + text(line) + text(secret)
    body = base64.b64encode(raw).decode()
    body = "\n".join(body[i:i + 70] for i in range(0, len(body), 70))
    return (f"-----BEGIN OPENSSH PRIVATE KEY-----\n{body}\n-----END OPENSSH PRIVATE KEY-----\n",
            "ssh-ed25519 " + base64.b64encode(line).decode())


def dropbear(text):
    raw = base64.b64decode("".join(l for l in text.split("\n") if l and not l.startswith("-----")))
    assert raw.startswith(b"openssh-key-v1\0" + struct.pack(">I", 4) + b"none"), "not an OpenSSH key, or it has a passphrase"
    at = raw.rindex(KIND) + len(KIND) + 4 + 32          # the second copy: in the private part, after the public key
    size, = struct.unpack_from(">I", raw, at)
    assert size == 64
    return KIND + raw[at:at + 4 + 64]
