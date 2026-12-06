// Copyright (c) 2026 The Freicoin Developers
//
// This program is free software: you can redistribute it and/or modify it under
// the terms of version 3 of the GNU Affero General Public License as published
// by the Free Software Foundation.
//
// This program is distributed in the hope that it will be useful, but WITHOUT
// ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
// FOR A PARTICULAR PURPOSE.  See the GNU Affero General Public License for more
// details.
//
// You should have received a copy of the GNU Affero General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#ifndef FREICOIN_CRYPTO_P521_H
#define FREICOIN_CRYPTO_P521_H

/*
 *  P-521 (secp521r1) ECDSA verification for extended-key leaves
 *  (doc/extkey-leaf.md, key types 0x12/0x13).
 *
 *  The only header consensus code includes.  The implementation is our
 *  variable-time verifier (crypto/p521_impl.h) on fiat-crypto field
 *  arithmetic; libecc (src/libecc) provides SHA-512 and, for the tests, a
 *  reference verifier (crypto/p521_internal.h).  No libecc header is
 *  included from here, so libecc's configuration defines (which change the
 *  size of its big-number types) are seen by the libecc translation units
 *  only.  To swap in another implementation, replace freicoin_p521_verify in
 *  crypto/p521.c.
 */

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Public key: tag 0x12 (y even) or 0x13 (y odd), then the 66-byte x coordinate. */
#define FREICOIN_P521_PUBKEY_SIZE 67
/** Signature: r and s, 66 bytes each, big-endian (IEEE P1363). */
#define FREICOIN_P521_SIGNATURE_SIZE 132
#define FREICOIN_P521_TAG_EVEN 0x12
#define FREICOIN_P521_TAG_ODD 0x13

/** Verify a P-521 ECDSA signature over SHA-512(msg).
 *
 *  Returns 1 if and only if all of these hold, 0 otherwise:
 *  - pubkey is 0x12 or 0x13 followed by x < p, and x is the x coordinate of
 *    a point on the curve (y is chosen by the parity in the tag);
 *  - sig is r || s with 1 <= r, s < n and s <= n/2 (low S);
 *  - the ECDSA equation holds for e = SHA-512(msg) (FIPS 186-5).
 *
 *  Deterministic and thread-safe; no heap allocation.
 */
int freicoin_p521_verify(const unsigned char pubkey[FREICOIN_P521_PUBKEY_SIZE],
                         const unsigned char sig[FREICOIN_P521_SIGNATURE_SIZE],
                         const unsigned char* msg, size_t msglen);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // FREICOIN_CRYPTO_P521_H
