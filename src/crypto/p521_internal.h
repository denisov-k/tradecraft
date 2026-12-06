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

#ifndef FREICOIN_CRYPTO_P521_INTERNAL_H
#define FREICOIN_CRYPTO_P521_INTERNAL_H

/*
 *  The pieces behind freicoin_p521_verify (crypto/p521.h), for its own
 *  implementation files, tests, fuzzing and benchmarks.  Consensus code uses
 *  crypto/p521.h only.
 */

#include <crypto/p521.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FREICOIN_P521_DIGEST_SIZE 64

/** SHA-512 of msg (the message scalar of P-521 ECDSA).  Returns 1 on success. */
int freicoin_p521_sha512(const unsigned char* msg, size_t msglen, unsigned char digest[FREICOIN_P521_DIGEST_SIZE]);

/** Verification from the SHA-512 digest, same rules as freicoin_p521_verify,
 *  on 64-bit field limbs (fe64) or 32-bit ones (fe32).  Where the compiler has
 *  no 128-bit integers, fe64 is the 32-bit build (have_fe64 returns 0). */
int freicoin_p521_verify_digest_fe64(const unsigned char pubkey[FREICOIN_P521_PUBKEY_SIZE], const unsigned char sig[FREICOIN_P521_SIGNATURE_SIZE], const unsigned char digest[FREICOIN_P521_DIGEST_SIZE]);
int freicoin_p521_verify_digest_fe32(const unsigned char pubkey[FREICOIN_P521_PUBKEY_SIZE], const unsigned char sig[FREICOIN_P521_SIGNATURE_SIZE], const unsigned char digest[FREICOIN_P521_DIGEST_SIZE]);
int freicoin_p521_have_fe64(void);

/** Internal checks of the verifier (field, points, scalars, tables): 0 if
 *  all pass, otherwise the number of the first failing group. */
int freicoin_p521_selftest_fe64(void);
int freicoin_p521_selftest_fe32(void);

/** The same verification with libecc (src/libecc): a slow, independent
 *  reference for tests and benchmarks.  Consensus code uses only libecc's
 *  SHA-512 (in freicoin_p521_sha512). */
int freicoin_p521_verify_libecc(const unsigned char pubkey[FREICOIN_P521_PUBKEY_SIZE], const unsigned char sig[FREICOIN_P521_SIGNATURE_SIZE], const unsigned char* msg, size_t msglen);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // FREICOIN_CRYPTO_P521_INTERNAL_H
