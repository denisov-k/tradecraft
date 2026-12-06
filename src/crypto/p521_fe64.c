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

/*
 *  P-521 verifier on fiat-crypto's 64-bit field arithmetic (9 limbs, needs
 *  unsigned __int128).  Without 128-bit integers the *_fe64 functions forward
 *  to the 32-bit build.  See p521_impl.h.
 */

#include <crypto/p521_internal.h>

#if defined(__SIZEOF_INT128__)

#include "fiat/p521_64.c"

#define P521_FN(name) freicoin_p521_##name##_fe64
#include "p521_impl.h"

int freicoin_p521_have_fe64(void) { return 1; }

#else

int freicoin_p521_have_fe64(void) { return 0; }

int freicoin_p521_verify_digest_fe64(const unsigned char pubkey[FREICOIN_P521_PUBKEY_SIZE], const unsigned char sig[FREICOIN_P521_SIGNATURE_SIZE], const unsigned char digest[64])
{
    return freicoin_p521_verify_digest_fe32(pubkey, sig, digest);
}

int freicoin_p521_selftest_fe64(void) { return freicoin_p521_selftest_fe32(); }

#endif
