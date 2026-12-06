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

#include <bench/bench.h>

#include <crypto/p521.h>
#include <crypto/p521_internal.h>
#include <hash.h>
#include <key.h>
#include <pubkey.h>
#include <uint256.h>
#include <util/strencodings.h>

#include <cassert>
#include <vector>

/*
 *  P-521 ECDSA verification (extended-key leaves, key types 0x12/0x13) next
 *  to secp256k1 ECDSA verification, to set EXTKEY_VALIDATION_WEIGHT_P521
 *  relative to the 50 a secp256k1 check costs.  P521Verify is what the node
 *  runs; P521VerifyFe32 is the build for compilers without 128-bit integers;
 *  P521VerifyLibecc is the reference used by the tests.
 */

// NIST CAVP 186-4 SigVer [P-521,SHA-512], vector 3 (result P), in the
// extended-key leaf key format (src/test/data/p521_ecdsa_sha512.json).
static const char* P521_PUBKEY = "130153eb2be05438e5c1effb41b413efc2843b927cbf19f0bc9cc14b693eee26394a0d8880dc946a06656bcd09871544a5f15c7a1fa68e00cdc728c7cfb9c448034867";
static const char* P521_MSG = "f69417bead3b1e208c4c99236bf84474a00de7f0b9dd23f991b6b60ef0fb3c62073a5a7abb1ef69dbbd8cf61e64200ca086dfd645b641e8d02397782da92d3542fbddf6349ac0b48b1b1d69fe462d1bb492f34dd40d137163843ac11bd099df719212c160cbebcb2ab6f3525e64846c887e1b52b52eced9447a3d31938593a87";
static const char* P521_SIG = "00dd633947446d0d51a96a0173c01125858abb2bece670af922a92dedcec067136c1fa92e5fa73d7116ac9c1a42b9cb642e4ac19310b049e48c53011ffc6e7461c3600efbdc6a414bb8d663bb5cdb7c586bccfe7589049076f98cee82cdb5d203fddb2e0ffb77954959dfa5ed0de850e42a86f5a63c5a6592e9b9b8bd1b40557b9cd0cc0";

static void P521Verify(benchmark::Bench& bench)
{
    const std::vector<unsigned char> pubkey = ParseHex(P521_PUBKEY);
    const std::vector<unsigned char> msg = ParseHex(P521_MSG);
    const std::vector<unsigned char> sig = ParseHex(P521_SIG);
    assert(pubkey.size() == FREICOIN_P521_PUBKEY_SIZE && sig.size() == FREICOIN_P521_SIGNATURE_SIZE);
    assert(freicoin_p521_verify(pubkey.data(), sig.data(), msg.data(), msg.size()) == 1);

    bench.unit("verification").run([&] {
        int ok = freicoin_p521_verify(pubkey.data(), sig.data(), msg.data(), msg.size());
        assert(ok == 1);
    });
}

static void P521VerifyFe32(benchmark::Bench& bench)
{
    const std::vector<unsigned char> pubkey = ParseHex(P521_PUBKEY);
    const std::vector<unsigned char> msg = ParseHex(P521_MSG);
    const std::vector<unsigned char> sig = ParseHex(P521_SIG);
    unsigned char digest[FREICOIN_P521_DIGEST_SIZE];
    assert(freicoin_p521_sha512(msg.data(), msg.size(), digest));
    assert(freicoin_p521_verify_digest_fe32(pubkey.data(), sig.data(), digest) == 1);

    bench.unit("verification").run([&] {
        unsigned char d[FREICOIN_P521_DIGEST_SIZE];
        int ok = freicoin_p521_sha512(msg.data(), msg.size(), d) && freicoin_p521_verify_digest_fe32(pubkey.data(), sig.data(), d);
        assert(ok == 1);
    });
}

static void P521VerifyLibecc(benchmark::Bench& bench)
{
    const std::vector<unsigned char> pubkey = ParseHex(P521_PUBKEY);
    const std::vector<unsigned char> msg = ParseHex(P521_MSG);
    const std::vector<unsigned char> sig = ParseHex(P521_SIG);
    assert(freicoin_p521_verify_libecc(pubkey.data(), sig.data(), msg.data(), msg.size()) == 1);

    bench.unit("verification").run([&] {
        int ok = freicoin_p521_verify_libecc(pubkey.data(), sig.data(), msg.data(), msg.size());
        assert(ok == 1);
    });
}

static void Secp256k1ECDSAVerify(benchmark::Bench& bench)
{
    ECC_Context ecc_context{};

    CKey key;
    key.Set(uint256::ONE.begin(), uint256::ONE.end(), /*fCompressedIn=*/true);
    const CPubKey pubkey = key.GetPubKey();
    const uint256 hash = Hash(std::vector<unsigned char>{1, 2, 3});
    std::vector<unsigned char> sig;
    assert(key.Sign(hash, sig));

    bench.unit("verification").run([&] {
        bool ok = pubkey.Verify(hash, sig);
        assert(ok);
    });
}

BENCHMARK(P521Verify, benchmark::PriorityLevel::HIGH);
BENCHMARK(P521VerifyFe32, benchmark::PriorityLevel::HIGH);
BENCHMARK(P521VerifyLibecc, benchmark::PriorityLevel::LOW);
BENCHMARK(Secp256k1ECDSAVerify, benchmark::PriorityLevel::HIGH);
