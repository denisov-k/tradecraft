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

#include <crypto/p521.h>
#include <crypto/p521_internal.h>
#include <test/fuzz/FuzzedDataProvider.h>
#include <test/fuzz/fuzz.h>

#include <cassert>
#include <vector>

/*
 *  The P-521 verifier (64-bit and 32-bit field limbs) against libecc on
 *  arbitrary keys, signatures and messages.  Inputs that start from a valid
 *  vector (src/test/data/p521_*.json) as the seed reach the deep paths.
 */
FUZZ_TARGET(p521_verify)
{
    FuzzedDataProvider provider(buffer.data(), buffer.size());
    std::vector<unsigned char> pubkey = provider.ConsumeBytes<unsigned char>(FREICOIN_P521_PUBKEY_SIZE);
    std::vector<unsigned char> sig = provider.ConsumeBytes<unsigned char>(FREICOIN_P521_SIGNATURE_SIZE);
    if (pubkey.size() != FREICOIN_P521_PUBKEY_SIZE || sig.size() != FREICOIN_P521_SIGNATURE_SIZE) return;
    const std::vector<unsigned char> msg = provider.ConsumeRemainingBytes<unsigned char>();

    unsigned char digest[FREICOIN_P521_DIGEST_SIZE];
    assert(freicoin_p521_sha512(msg.data(), msg.size(), digest));
    const int api = freicoin_p521_verify(pubkey.data(), sig.data(), msg.data(), msg.size());
    const int fe64 = freicoin_p521_verify_digest_fe64(pubkey.data(), sig.data(), digest);
    const int fe32 = freicoin_p521_verify_digest_fe32(pubkey.data(), sig.data(), digest);
    const int reference = freicoin_p521_verify_libecc(pubkey.data(), sig.data(), msg.data(), msg.size());
    assert(api == fe64);
    assert(fe64 == fe32);
    assert(fe64 == reference);
}
