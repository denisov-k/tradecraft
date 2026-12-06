#!/usr/bin/env python3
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
'''
Generate src/test/data/p521_constructed.json: P-521 ECDSA-SHA512 vectors
aimed at the corners of the verifier (src/crypto/p521_impl.h) that random
signatures never reach, plus ordinary random signatures.  Same format as
p521_ecdsa_sha512.json: [comment, pubkey, msg, sig, valid], where valid is
the plain ECDSA verdict (p521_tests applies the low-S rule).

Most corner cases choose R, s and the message first and then solve for the
public key Q = (R - u1*G) / u2, which makes (r, s) a valid signature of the
message under Q (the technique of Wycheproof's special-case vectors).

Uses test/functional/test_framework/p521.py (checked against Wycheproof and
CAVP by p521_tests).  Deterministic.

Usage: gen_p521_constructed_vectors.py > src/test/data/p521_constructed.json
'''
import hashlib
import json
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..', '..', 'test', 'functional'))
from test_framework.p521 import (  # noqa: E402
    A, B, FIELD_BYTES, G, N, P, P521Key, encode_pubkey, message_scalar,
    point_add, point_mul, verify,
)


def det(label, i=0):
    """Deterministic scalar in [1, n-1]."""
    h = hashlib.sha512(f'{label}/{i}'.encode()).digest() * 2
    return int.from_bytes(h, 'big') % (N - 1) + 1


def neg(pt):
    return None if pt is None else (pt[0], (P - pt[1]) % P)


def lift_x(x):
    """A point with this x, or None."""
    if not 0 <= x < P:
        return None
    rhs = (x * x * x + A * x + B) % P
    y = pow(rhs, (P + 1) // 4, P)
    return (x, y) if y * y % P == rhs else None


def sig_bytes(r, s):
    return r.to_bytes(FIELD_BYTES, 'big') + s.to_bytes(FIELD_BYTES, 'big')


def solve_key(R, r, s, msg):
    """Q such that (r, s) is a valid signature of msg under Q, given R with
    x(R) = r (mod n); None if Q would be infinity."""
    e = message_scalar(msg)
    w = pow(s, -1, N)
    u1, u2 = e * w % N, r * w % N
    return point_mul(pow(u2, -1, N), point_add(R, neg(point_mul(u1, G))))


entries = []


def add(comment, pt, msg, sig, valid):
    assert pt is not None
    pubkey = encode_pubkey(pt)
    # the Python reference agrees with the claimed verdict (without low S)
    assert verify(pubkey, sig, msg, require_low_s=False) == valid, comment
    entries.append([comment, pubkey.hex(), msg.hex(), sig.hex(), valid])


def low(s):
    return s if s <= N // 2 else N - s


def main():
    # Random keys, messages of several lengths, low and high S.
    for i in range(24):
        key = P521Key(det('key', i))
        msg = hashlib.sha256(f'msg {i}'.encode()).digest()[: [0, 1, 32, 32, 111, 128][i % 6]]
        if i % 6 == 4:
            msg = bytes(range(256)) * 4  # 1024 bytes
        add(f'random key {i}, {len(msg)}-byte message', key.point, msg, key.sign(msg), True)
        if i % 4 == 0:
            add(f'random key {i}, high S', key.point, msg, key.sign(msg, low_s=False), True)

    # Small and extreme private keys: Q = G, -G, 2G, 3G, (n-2)G.
    for d in (1, N - 1, 2, 3, N - 2):
        key = P521Key(d)
        msg = f'key {d}'.encode()
        add(f'private key {d if d < 10 else "n - " + str(N - d)}', key.point, msg, key.sign(msg), True)
    # Q = G signed with nonce 1 and n - 1 (R = G, R = -G)
    for k in (1, N - 1):
        key = P521Key(1)
        add(f'Q = G, nonce {"1" if k == 1 else "n - 1"}', key.point, b'nonce', key.sign(b'nonce', nonce=k), True)

    # s at the low-S boundary and s = 1: pick R = kG and s, solve for the key.
    for label, s in (('s = 1', 1), ('s = 2', 2), ('s = floor(n/2) (largest low S)', N // 2),
                     ('s = floor(n/2) + 1 (smallest high S)', N // 2 + 1), ('s = n - 1', N - 1)):
        R = point_mul(det('R for ' + label), G)
        r = R[0] % N
        msg = label.encode()
        add(label, solve_key(R, r, s, msg), msg, sig_bytes(r, s), True)

    # x(R) >= n: r = x(R) - n.  Only possible for r < p - n (about 2^-260 of
    # all signatures), so random tests never reach it.
    x = N
    found = 0
    while found < 2:
        R = lift_x(x)
        if R is not None:
            for sign, Rs in (('', R), (', -R', neg(R))):
                r = x - N
                s = low(det(f'large x {x}{sign}'))
                msg = f'large x {found}{sign}'.encode()
                Q = solve_key(Rs, r, s, msg)
                add(f'x(R) = r + n >= n ({found}{sign})', Q, msg, sig_bytes(r, s), True)
                # r = x(R) itself is out of range
                add(f'x(R) >= n, r = x(R) not reduced ({found}{sign})', Q, msg, sig_bytes(x, s), False)
                # the r + n check must not fire for a wrong r
                add(f'x(R) >= n, r off by one ({found}{sign})', Q, msg, sig_bytes(r + 1, s), False)
            found += 1
        x += 1

    # Smallest and largest r: x(R) = r directly.
    for label, xs in (('smallest r', range(1, 1000)), ('largest r', range(N - 1, N - 1000, -1))):
        for x in xs:
            R = lift_x(x)
            if R is not None:
                s = low(det(label))
                msg = label.encode()
                add(f'{label} ({x if x < 1000 else "n - " + str(N - x)})', solve_key(R, x, s, msg), msg, sig_bytes(x, s), True)
                break

    # u1 = u2 = 1 and u1 = 1, u2 = n - 1: shortest scalars and a long one.
    # s = e, r = e (or n - e) with x(R) = r, R = G + Q (or G - Q).
    for label, minus in (('u1 = u2 = 1', False), ('u1 = 1, u2 = n - 1', True)):
        for i in range(1000):
            msg = f'{label} {i}'.encode()
            e = message_scalar(msg)
            r = (N - e) if minus else e
            R = lift_x(r)
            if R is None:
                continue
            s = e  # < 2^512 < n/2: low S
            Q = point_add(R, neg(G))
            if minus:
                Q = neg(Q)  # G + (n - 1) Q = G - Q = R
            add(label, Q, msg, sig_bytes(r, s), True)
            break

    # R is the point at infinity: Q = -(e/r) G, so u1 G + u2 Q = 0.
    for i in range(2):
        msg = f'infinity {i}'.encode()
        e = message_scalar(msg)
        r = det('infinity r', i)
        s = low(det('infinity s', i))
        Q = point_mul((-e * pow(r, -1, N)) % N, G)
        add(f'u1 G + u2 Q = infinity ({i})', Q, msg, sig_bytes(r, s), False)

    # u1 G = u2 Q: the sum is a doubling.  Q = (u1/u2) G with R = 2 u1 G.
    for i in range(2):
        msg = f'doubling {i}'.encode()
        e = message_scalar(msg)
        s = low(det('doubling s', i))
        u1 = e * pow(s, -1, N) % N
        R = point_mul(2 * u1 % N, G)
        r = R[0] % N
        u2 = r * pow(s, -1, N) % N
        Q = point_mul(u1 * pow(u2, -1, N) % N, G)
        add(f'u1 G = u2 Q ({i})', Q, msg, sig_bytes(r, s), True)
        add(f'u1 G = -u2 Q ({i})', neg(Q), msg, sig_bytes(r, s), False)

    out = [["Format: [comment, pubkey (0x12/0x13 || x), msg, sig (r || s), valid]. "
            "Generated by contrib/testgen/gen_p521_constructed_vectors.py: corner cases "
            "of the verifier and random signatures; valid is the verdict without the low-S rule."]]
    out += entries
    print('[')
    print(',\n'.join(json.dumps(e) for e in out))
    print(']')


if __name__ == '__main__':
    main()
