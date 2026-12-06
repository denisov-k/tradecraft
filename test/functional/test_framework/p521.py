# Copyright (c) 2026 The Freicoin Developers
#
# This program is free software: you can redistribute it and/or modify it under
# the terms of version 3 of the GNU Affero General Public License as published
# by the Free Software Foundation.
#
# This program is distributed in the hope that it will be useful, but WITHOUT
# ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
# FOR A PARTICULAR PURPOSE.  See the GNU Affero General Public License for more
# details.
#
# You should have received a copy of the GNU Affero General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
"""Test-only P-521 (secp521r1) ECDSA-SHA512, in the key format of extended-key
leaves (doc/extkey-leaf.md, key types 0x12/0x13).

Public key: 0x12 (y even) or 0x13 (y odd) || x (66 bytes, big-endian).
Signature: r || s (66 bytes each, big-endian), low S, over SHA-512 of the
message (for scripts: the 32-byte signature hash).

WARNING: slow, not constant time, deterministic nonces derived ad hoc. Do not
use for anything but tests."""
import hashlib
import unittest

P = 2**521 - 1
A = P - 3
B = 0x0051953EB9618E1C9A1F929A21A0B68540EEA2DA725B99B315F3B8B489918EF109E156193951EC7E937B1652C0BD3BB1BF073573DF883D2C34F1EF451FD46B503F00
N = 0x01FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFA51868783BF2F966B7FCC0148F709A5D03BB5C9B8899C47AEBB6FB71E91386409
GX = 0x00C6858E06B70404E9CD9E3ECB662395B4429C648139053FB521F828AF606B4D3DBAA14B5E77EFE75928FE1DC127A2FFA8DE3348B3C1856A429BF97E7E31C2E5BD66
GY = 0x011839296A789A3BC0045C8A5FB42C7D1BD998F54449579B446817AFBD17273E662C97EE72995EF42640C550B9013FAD0761353C7086A272C24088BE94769FD16650
G = (GX, GY)

FIELD_BYTES = 66
PUBKEY_SIZE = 67
SIGNATURE_SIZE = 132
TAG_EVEN = 0x12
TAG_ODD = 0x13


def on_curve(pt):
    if pt is None:
        return False
    x, y = pt
    return 0 <= x < P and 0 <= y < P and (y * y - (x * x * x + A * x + B)) % P == 0


def point_add(p1, p2):
    """Affine point addition; None is the point at infinity."""
    if p1 is None:
        return p2
    if p2 is None:
        return p1
    (x1, y1), (x2, y2) = p1, p2
    if x1 == x2:
        if (y1 + y2) % P == 0:
            return None
        lam = (3 * x1 * x1 + A) * pow(2 * y1, -1, P) % P
    else:
        lam = (y2 - y1) * pow(x2 - x1, -1, P) % P
    x3 = (lam * lam - x1 - x2) % P
    return (x3, (lam * (x1 - x3) - y1) % P)


def point_mul(k, pt):
    result = None
    addend = pt
    while k:
        if k & 1:
            result = point_add(result, addend)
        addend = point_add(addend, addend)
        k >>= 1
    return result


def encode_pubkey(pt):
    x, y = pt
    return bytes([TAG_EVEN | (y & 1)]) + x.to_bytes(FIELD_BYTES, 'big')


def decode_pubkey(data):
    """Return the point for a 67-byte key, or None if it is not a valid key."""
    if len(data) != PUBKEY_SIZE or data[0] not in (TAG_EVEN, TAG_ODD):
        return None
    x = int.from_bytes(data[1:], 'big')
    if x >= P:
        return None
    rhs = (x * x * x + A * x + B) % P
    y = pow(rhs, (P + 1) // 4, P)  # P = 3 (mod 4)
    if y * y % P != rhs:
        return None
    if (y & 1) != (data[0] & 1):
        y = P - y
    return (x, y)


def message_scalar(msg):
    # SHA-512 is shorter than n (521 bits), so no truncation (FIPS 186-5)
    return int.from_bytes(hashlib.sha512(msg).digest(), 'big')


class P521Key:
    """A P-521 private key."""

    def __init__(self, secret):
        assert 1 <= secret < N
        self.secret = secret
        self.point = point_mul(secret, G)

    @classmethod
    def from_seed(cls, seed):
        """Deterministic key from a byte string."""
        return cls(int.from_bytes(hashlib.sha512(b'P521Key' + seed).digest() * 2, 'big') % (N - 1) + 1)

    def get_pubkey(self):
        return encode_pubkey(self.point)

    def sign(self, msg, low_s=True, nonce=None):
        """Sign msg (hashed with SHA-512 here). Returns r || s."""
        e = message_scalar(msg)
        k = nonce
        if k is None:
            k = int.from_bytes(hashlib.sha512(b'P521Nonce' + self.secret.to_bytes(FIELD_BYTES, 'big') + msg).digest() * 2, 'big') % (N - 1) + 1
        r = point_mul(k, G)[0] % N
        assert r != 0
        s = pow(k, -1, N) * (e + r * self.secret) % N
        assert s != 0
        if low_s and s > N // 2:
            s = N - s
        if not low_s and s <= N // 2:
            s = N - s
        return r.to_bytes(FIELD_BYTES, 'big') + s.to_bytes(FIELD_BYTES, 'big')


def verify(pubkey, sig, msg, require_low_s=True):
    """Verify like the node (crypto/p521.c)."""
    pt = decode_pubkey(pubkey)
    if pt is None or len(sig) != SIGNATURE_SIZE:
        return False
    r = int.from_bytes(sig[:FIELD_BYTES], 'big')
    s = int.from_bytes(sig[FIELD_BYTES:], 'big')
    if not (1 <= r < N and 1 <= s < N):
        return False
    if require_low_s and s > N // 2:
        return False
    w = pow(s, -1, N)
    e = message_scalar(msg)
    R = point_add(point_mul(e * w % N, G), point_mul(r * w % N, pt))
    return R is not None and R[0] % N == r


class TestFrameworkP521(unittest.TestCase):
    def test_curve(self):
        self.assertTrue(on_curve(G))
        self.assertIsNone(point_mul(N, G))

    def test_sign_verify(self):
        key = P521Key.from_seed(b'test')
        pub = key.get_pubkey()
        self.assertEqual(decode_pubkey(pub), key.point)
        msg = bytes(range(32))
        sig = key.sign(msg)
        self.assertTrue(verify(pub, sig, msg))
        self.assertFalse(verify(pub, sig, msg[::-1]))
        high = key.sign(msg, low_s=False)
        self.assertFalse(verify(pub, high, msg))
        self.assertTrue(verify(pub, high, msg, require_low_s=False))
        self.assertFalse(verify(bytes([pub[0] ^ 1]) + pub[1:], sig, msg))
