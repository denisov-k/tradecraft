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

#include <test/data/p521_constructed.json.h>
#include <test/data/p521_ecdsa_sha512.json.h>

#include <crypto/p521.h>
#include <crypto/p521_internal.h>
#include <random.h>
#include <script/interpreter.h>
#include <script/script.h>
#include <script/script_error.h>
#include <test/util/json.h>
#include <test/util/setup_common.h>
#include <util/strencodings.h>

#include <boost/test/unit_test.hpp>

#include <univalue.h>

#include <algorithm>
#include <array>
#include <string>
#include <vector>

/*
 *  P-521 key type of extended-key leaves (doc/extkey-leaf.md): the verifier
 *  (64-bit and 32-bit field limbs) against known-answer and constructed
 *  vectors and against libecc, its internal self-test, and the interpreter's
 *  handling of key types 0x12/0x13.
 */

namespace {

using Bytes = std::vector<unsigned char>;

constexpr size_t FIELD_BYTES = 66;

/** secp521r1 group order n, big-endian. */
const std::array<unsigned char, FIELD_BYTES> ORDER{
    0x01, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xfa, 0x51, 0x86, 0x87, 0x83, 0xbf, 0x2f, 0x96, 0x6b, 0x7f, 0xcc,
    0x01, 0x48, 0xf7, 0x09, 0xa5, 0xd0, 0x3b, 0xb5, 0xc9, 0xb8, 0x89,
    0x9c, 0x47, 0xae, 0xbb, 0x6f, 0xb7, 0x1e, 0x91, 0x38, 0x64, 0x09,
};

/** Big-endian shift right by one bit. */
std::array<unsigned char, FIELD_BYTES> Half(const std::array<unsigned char, FIELD_BYTES>& a)
{
    std::array<unsigned char, FIELD_BYTES> out{};
    unsigned carry = 0;
    for (size_t i = 0; i < FIELD_BYTES; ++i) {
        out[i] = (unsigned char)((a[i] >> 1) | (carry << 7));
        carry = a[i] & 1;
    }
    return out;
}

/** s of an r || s signature is at most floor(n/2) (computed here independently of crypto/p521.c). */
bool IsLowS(const Bytes& sig)
{
    static const auto half_order = Half(ORDER);
    return !std::lexicographical_compare(half_order.begin(), half_order.end(), sig.begin() + FIELD_BYTES, sig.end());
}

/** r || (n - s): the other valid signature for the same message and key. */
Bytes NegateS(const Bytes& sig)
{
    Bytes out(sig);
    int borrow = 0;
    for (size_t i = FIELD_BYTES; i-- > 0;) {
        int d = int(ORDER[i]) - int(sig[FIELD_BYTES + i]) - borrow;
        borrow = d < 0 ? 1 : 0;
        out[FIELD_BYTES + i] = (unsigned char)(d + 256 * borrow);
    }
    BOOST_REQUIRE_EQUAL(borrow, 0);
    return out;
}

/** The node's check of a signature without its hash type byte: sizes, then
 *  freicoin_p521_verify.  Also checks that the 64-bit and 32-bit builds of
 *  the verifier agree with it. */
bool Verify(const Bytes& pubkey, const Bytes& sig, const Bytes& msg)
{
    if (pubkey.size() != FREICOIN_P521_PUBKEY_SIZE || sig.size() != FREICOIN_P521_SIGNATURE_SIZE) return false;
    const bool api = freicoin_p521_verify(pubkey.data(), sig.data(), msg.data(), msg.size()) == 1;
    unsigned char digest[FREICOIN_P521_DIGEST_SIZE];
    BOOST_REQUIRE(freicoin_p521_sha512(msg.data(), msg.size(), digest));
    const bool fe64 = freicoin_p521_verify_digest_fe64(pubkey.data(), sig.data(), digest) == 1;
    const bool fe32 = freicoin_p521_verify_digest_fe32(pubkey.data(), sig.data(), digest) == 1;
    BOOST_CHECK_EQUAL(api, fe64);
    BOOST_CHECK_EQUAL(api, fe32);
    return api;
}

/** Verify, also checked against libecc (about 40 ms per call). */
bool VerifyWithReference(const Bytes& pubkey, const Bytes& sig, const Bytes& msg, const std::string& what)
{
    const bool fast = Verify(pubkey, sig, msg);
    if (pubkey.size() == FREICOIN_P521_PUBKEY_SIZE && sig.size() == FREICOIN_P521_SIGNATURE_SIZE) {
        const bool reference = freicoin_p521_verify_libecc(pubkey.data(), sig.data(), msg.data(), msg.size()) == 1;
        BOOST_CHECK_MESSAGE(fast == reference, what << ": verifier " << fast << ", libecc " << reference);
    }
    return fast;
}

struct KnownAnswer {
    std::string comment;
    Bytes pubkey, msg, sig;
    bool valid; //!< the source's verdict (without the low-S rule)
};

std::vector<KnownAnswer> ReadVectors(const std::string& json = json_tests::p521_ecdsa_sha512)
{
    std::vector<KnownAnswer> out;
    UniValue tests = read_json(json);
    for (unsigned int i = 0; i < tests.size(); ++i) {
        const UniValue& test = tests[i];
        if (test.size() == 1) continue; // comment
        BOOST_REQUIRE_EQUAL(test.size(), 5U);
        out.push_back({test[0].get_str(), ParseHex(test[1].get_str()), ParseHex(test[2].get_str()), ParseHex(test[3].get_str()), test[4].get_bool()});
    }
    return out;
}

/** A vector the node accepts, as the base of the edge cases. */
KnownAnswer GoodVector()
{
    for (const KnownAnswer& v : ReadVectors()) {
        if (v.valid && v.sig.size() == FREICOIN_P521_SIGNATURE_SIZE && IsLowS(v.sig)) return v;
    }
    BOOST_FAIL("no valid low-S vector");
    return {};
}

/** Checks P-521 signatures against a fixed message instead of a signature
 *  hash, so the interpreter's dispatch can be tested with the vectors. */
class VectorSignatureChecker : public BaseSignatureChecker
{
    Bytes m_msg;

public:
    mutable int p521_calls{0};
    mutable int ecdsa_calls{0};

    explicit VectorSignatureChecker(Bytes msg) : m_msg(std::move(msg)) {}

    bool CheckECDSASignature(const Bytes& sig, const Bytes& pubkey, const CScript& script_code, SigVersion sigversion) const override
    {
        ++ecdsa_calls;
        return false;
    }

    bool CheckP521Signature(const Bytes& sig, const Bytes& pubkey, const CScript& script_code, SigVersion sigversion) const override
    {
        ++p521_calls;
        BOOST_CHECK(sigversion == SigVersion::WITNESS_V0);
        BOOST_CHECK(!script_code.empty() && script_code[0] == WITNESS_V0_LEAF_EXTKEY);
        if (sig.empty()) return false;
        return Verify(pubkey, Bytes(sig.begin(), sig.end() - 1), m_msg);
    }
};

/** Script truth value of a stack element (as CastToBool in the interpreter). */
bool IsTrue(const Bytes& v)
{
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] != 0) return !(i == v.size() - 1 && v[i] == 0x80); // negative zero is false
    }
    return false;
}

constexpr int64_t WEIGHT_BUDGET{10000};
constexpr unsigned int FLAGS{SCRIPT_VERIFY_P2SH | SCRIPT_VERIFY_WITNESS | SCRIPT_VERIFY_STRICTENC | SCRIPT_VERIFY_NULLFAIL | SCRIPT_VERIFY_WITNESS_PUBKEYTYPE | SCRIPT_VERIFY_EXTKEY_LEAF | SCRIPT_VERIFY_DISCOURAGE_UPGRADABLE_PUBKEYTYPE};

struct EvalResult {
    bool ok;
    ScriptError err;
    bool top;            //!< top stack element as a boolean (if ok)
    int64_t weight_used; //!< validation weight spent (extended-key leaf)
};

/** Run `script` on `stack` as witness v0 code, in an extended-key leaf
 *  (as VerifyWitnessProgram sets it up for leaf version 0x01) or not. */
EvalResult Eval(std::vector<Bytes> stack, const CScript& script, const BaseSignatureChecker& checker, bool extkey_leaf, unsigned int flags = FLAGS)
{
    ScriptExecutionData execdata;
    if (extkey_leaf) {
        execdata.m_extkey_leaf = true;
        execdata.m_validation_weight_left = WEIGHT_BUDGET;
        execdata.m_validation_weight_left_init = true;
    }
    EvalResult res{};
    res.ok = EvalScript(stack, script, flags, checker, SigVersion::WITNESS_V0, execdata, &res.err);
    res.top = res.ok && !stack.empty() && IsTrue(stack.back());
    res.weight_used = extkey_leaf ? WEIGHT_BUDGET - execdata.m_validation_weight_left : 0;
    return res;
}

Bytes WithHashType(Bytes sig, unsigned char hash_type = SIGHASH_ALL)
{
    sig.push_back(hash_type);
    return sig;
}

} // namespace

BOOST_FIXTURE_TEST_SUITE(p521_tests, BasicTestingSetup)

BOOST_AUTO_TEST_CASE(p521_known_answer)
{
    const std::vector<KnownAnswer> vectors = ReadVectors();
    BOOST_CHECK_EQUAL(vectors.size(), 318U + 15U);

    int accepted = 0, high_s = 0;
    for (const KnownAnswer& v : vectors) {
        // Extended-key leaves accept what the source accepts, and only with low S.
        const bool expected = v.valid && v.sig.size() == FREICOIN_P521_SIGNATURE_SIZE && IsLowS(v.sig);
        BOOST_CHECK_MESSAGE(VerifyWithReference(v.pubkey, v.sig, v.msg, v.comment) == expected, v.comment);
        accepted += expected;
        if (v.valid && v.sig.size() == FREICOIN_P521_SIGNATURE_SIZE && !IsLowS(v.sig)) {
            // The low-S twin of a valid high-S signature is accepted.
            ++high_s;
            BOOST_CHECK_MESSAGE(Verify(v.pubkey, NegateS(v.sig), v.msg), v.comment + " (low-S twin)");
        }
        // A valid signature does not verify for another message.
        if (expected) {
            Bytes msg = v.msg;
            msg.push_back(0);
            BOOST_CHECK_MESSAGE(!Verify(v.pubkey, v.sig, msg), v.comment + " (other message)");
        }
    }
    BOOST_CHECK(accepted > 100);
    BOOST_CHECK(high_s > 100);
}

BOOST_AUTO_TEST_CASE(p521_selftest)
{
    // Field, point and scalar arithmetic, the generator table, decompression.
    BOOST_CHECK_EQUAL(freicoin_p521_selftest_fe64(), 0);
    BOOST_CHECK_EQUAL(freicoin_p521_selftest_fe32(), 0);
    BOOST_TEST_MESSAGE("64-bit field limbs: " << (freicoin_p521_have_fe64() ? "yes" : "no (32-bit build used)"));
}

BOOST_AUTO_TEST_CASE(p521_constructed_vectors)
{
    // Corner cases (x(R) >= n, R at infinity, a final doubling, extreme r, s,
    // u1, u2 and keys) and random signatures: contrib/testgen/gen_p521_constructed_vectors.py
    const std::vector<KnownAnswer> vectors = ReadVectors(json_tests::p521_constructed);
    BOOST_CHECK_EQUAL(vectors.size(), 64U);
    int accepted = 0;
    for (const KnownAnswer& v : vectors) {
        const bool expected = v.valid && IsLowS(v.sig);
        BOOST_CHECK_MESSAGE(VerifyWithReference(v.pubkey, v.sig, v.msg, v.comment) == expected, v.comment);
        accepted += expected;
    }
    BOOST_CHECK(accepted > 40);
}

BOOST_AUTO_TEST_CASE(p521_mutations)
{
    // Damaged valid signatures, keys and messages are refused, by the
    // verifier and (for a sample) by libecc.
    std::vector<KnownAnswer> valid;
    for (const std::string& json : {json_tests::p521_ecdsa_sha512, json_tests::p521_constructed}) {
        for (const KnownAnswer& v : ReadVectors(json)) {
            if (v.valid && v.sig.size() == FREICOIN_P521_SIGNATURE_SIZE && IsLowS(v.sig)) valid.push_back(v);
        }
    }
    BOOST_REQUIRE(valid.size() > 100);

    FastRandomContext rng{uint256::ONE};
    int checked = 0, with_reference = 0;
    for (const KnownAnswer& v : valid) {
        for (int m = 0; m < 6; ++m) {
            Bytes pubkey = v.pubkey, sig = v.sig, msg = v.msg;
            switch (m) {
            case 0: // a bit of x
                pubkey[1 + rng.randrange(FIELD_BYTES)] ^= (unsigned char)(1 << rng.randrange(8));
                break;
            case 1: // a bit of r
                sig[rng.randrange(FIELD_BYTES)] ^= (unsigned char)(1 << rng.randrange(8));
                break;
            case 2: // a bit of s
                sig[FIELD_BYTES + rng.randrange(FIELD_BYTES)] ^= (unsigned char)(1 << rng.randrange(8));
                break;
            case 3: // a bit of the message, or one more byte
                if (msg.empty() || rng.randbool()) {
                    msg.push_back((unsigned char)rng.randbits(8));
                } else {
                    msg[rng.randrange(msg.size())] ^= (unsigned char)(1 << rng.randrange(8));
                }
                break;
            case 4: // r + 1 (r < n - 1 in all vectors but one)
                for (size_t i = FIELD_BYTES; i-- > 0 && ++sig[i] == 0;) {}
                break;
            case 5: // the other y
                pubkey[0] ^= 1;
                break;
            }
            const std::string what = v.comment + " (mutation " + std::to_string(m) + ")";
            const bool ok = (checked % 23 == 0) ? (++with_reference, VerifyWithReference(pubkey, sig, msg, what)) : Verify(pubkey, sig, msg);
            BOOST_CHECK_MESSAGE(!ok, what);
            ++checked;
        }
    }
    BOOST_CHECK(with_reference > 30);
}

BOOST_AUTO_TEST_CASE(p521_key_and_signature_edge_cases)
{
    const KnownAnswer v = GoodVector();
    BOOST_REQUIRE(Verify(v.pubkey, v.sig, v.msg));

    // Tag: only 0x12/0x13, and it selects y; the other parity is the negated key.
    for (unsigned char tag : {0x00, 0x02, 0x03, 0x04, 0x11, 0x14, 0xff}) {
        Bytes key = v.pubkey;
        key[0] = tag;
        BOOST_CHECK(!Verify(key, v.sig, v.msg));
    }
    Bytes flipped = v.pubkey;
    flipped[0] ^= 1;
    BOOST_CHECK(!Verify(flipped, v.sig, v.msg));

    // x >= p
    Bytes x_is_p(FREICOIN_P521_PUBKEY_SIZE, 0xff);
    x_is_p[0] = v.pubkey[0];
    x_is_p[1] = 0x01; // p = 2^521 - 1
    BOOST_CHECK(!Verify(x_is_p, v.sig, v.msg));
    Bytes x_too_big(FREICOIN_P521_PUBKEY_SIZE, 0xff);
    x_too_big[0] = v.pubkey[0];
    BOOST_CHECK(!Verify(x_too_big, v.sig, v.msg));

    // x not on the curve: x^3 - 3x + b is not a square for x = 3.
    for (unsigned char tag : {FREICOIN_P521_TAG_EVEN, FREICOIN_P521_TAG_ODD}) {
        Bytes off_curve(FREICOIN_P521_PUBKEY_SIZE, 0x00);
        off_curve[0] = tag;
        off_curve.back() = 3;
        BOOST_CHECK(!Verify(off_curve, v.sig, v.msg));
    }

    // Wrong lengths
    BOOST_CHECK(!Verify(Bytes(v.pubkey.begin(), v.pubkey.end() - 1), v.sig, v.msg));
    Bytes long_key = v.pubkey;
    long_key.push_back(0);
    BOOST_CHECK(!Verify(long_key, v.sig, v.msg));
    BOOST_CHECK(!Verify(v.pubkey, Bytes(v.sig.begin(), v.sig.end() - 1), v.msg));
    Bytes long_sig = v.sig;
    long_sig.push_back(0);
    BOOST_CHECK(!Verify(v.pubkey, long_sig, v.msg));

    // High S
    BOOST_CHECK(!Verify(v.pubkey, NegateS(v.sig), v.msg));

    // r = 0, s = 0, r = n
    Bytes zero_r = v.sig;
    std::fill(zero_r.begin(), zero_r.begin() + FIELD_BYTES, 0);
    BOOST_CHECK(!Verify(v.pubkey, zero_r, v.msg));
    Bytes zero_s = v.sig;
    std::fill(zero_s.begin() + FIELD_BYTES, zero_s.end(), 0);
    BOOST_CHECK(!Verify(v.pubkey, zero_s, v.msg));
    Bytes r_is_n = v.sig;
    std::copy(ORDER.begin(), ORDER.end(), r_is_n.begin());
    BOOST_CHECK(!Verify(v.pubkey, r_is_n, v.msg));

    // Every single bit flip of the signature breaks it.
    for (size_t bit = 0; bit < v.sig.size() * 8; bit += 7) {
        Bytes bad = v.sig;
        bad[bit / 8] ^= (unsigned char)(1 << (bit % 8));
        BOOST_CHECK(!Verify(v.pubkey, bad, v.msg));
    }
}

BOOST_AUTO_TEST_CASE(p521_interpreter_dispatch)
{
    const KnownAnswer v = GoodVector();
    const Bytes sig = WithHashType(v.sig);
    const CScript checksig = CScript() << v.pubkey << OP_CHECKSIG;

    // Valid: true, costs the P-521 weight.
    {
        VectorSignatureChecker checker(v.msg);
        EvalResult r = Eval({sig}, checksig, checker, /*extkey_leaf=*/true);
        BOOST_CHECK(r.ok && r.top);
        BOOST_CHECK_EQUAL(r.weight_used, EXTKEY_VALIDATION_WEIGHT_P521);
        BOOST_CHECK_EQUAL(checker.p521_calls, 1);
        BOOST_CHECK_EQUAL(checker.ecdsa_calls, 0);
    }
    // Empty signature: plain false, no weight.
    {
        VectorSignatureChecker checker(v.msg);
        EvalResult r = Eval({Bytes{}}, checksig, checker, true);
        BOOST_CHECK(r.ok && !r.top);
        BOOST_CHECK_EQUAL(r.weight_used, 0);
    }
    // Failing non-empty signatures: NULLFAIL (wrong message, high S, wrong
    // size, invalid key).
    {
        VectorSignatureChecker checker(Bytes(v.msg.rbegin(), v.msg.rend()));
        EvalResult r = Eval({sig}, checksig, checker, true);
        BOOST_CHECK(!r.ok && r.err == SCRIPT_ERR_NULLFAIL);
    }
    {
        VectorSignatureChecker checker(v.msg);
        BOOST_CHECK_EQUAL(Eval({WithHashType(NegateS(v.sig))}, checksig, checker, true).err, SCRIPT_ERR_NULLFAIL);
        BOOST_CHECK_EQUAL(Eval({Bytes(sig.begin() + 1, sig.end())}, checksig, checker, true).err, SCRIPT_ERR_NULLFAIL);
        Bytes off_curve(FREICOIN_P521_PUBKEY_SIZE, 0x00);
        off_curve[0] = FREICOIN_P521_TAG_EVEN;
        off_curve.back() = 3;
        EvalResult r = Eval({sig}, CScript() << off_curve << OP_CHECKSIG, checker, true);
        BOOST_CHECK(!r.ok && r.err == SCRIPT_ERR_NULLFAIL);
        // ... and with an empty signature an invalid key is just false.
        r = Eval({Bytes{}}, CScript() << off_curve << OP_CHECKSIG, checker, true);
        BOOST_CHECK(r.ok && !r.top);
    }
    // NULLFAIL does not depend on the flag here (witness scripts enforce it):
    // a high S fails the script whatever the flags say.
    {
        VectorSignatureChecker checker(v.msg);
        EvalResult r = Eval({WithHashType(NegateS(v.sig))}, checksig, checker, true, FLAGS & ~SCRIPT_VERIFY_NULLFAIL);
        BOOST_CHECK(!r.ok && r.err == SCRIPT_ERR_NULLFAIL);
    }
    // Wrong key size: the script fails whatever the signature.
    {
        VectorSignatureChecker checker(v.msg);
        const CScript short_key = CScript() << Bytes(v.pubkey.begin(), v.pubkey.end() - 1) << OP_CHECKSIG;
        BOOST_CHECK_EQUAL(Eval({sig}, short_key, checker, true).err, SCRIPT_ERR_PUBKEYTYPE);
        BOOST_CHECK_EQUAL(Eval({Bytes{}}, short_key, checker, true).err, SCRIPT_ERR_PUBKEYTYPE);
        BOOST_CHECK_EQUAL(checker.p521_calls, 0);
    }
    // Undefined sighash type: refused under STRICTENC, like secp256k1.
    {
        VectorSignatureChecker checker(v.msg);
        BOOST_CHECK_EQUAL(Eval({WithHashType(v.sig, 0x05)}, checksig, checker, true).err, SCRIPT_ERR_SIG_HASHTYPE);
        BOOST_CHECK_EQUAL(Eval({WithHashType(v.sig, SIGHASH_SINGLE | SIGHASH_ANYONECANPAY)}, checksig, checker, true).ok, true);
    }
    // Validation weight: a budget below the cost fails the input.
    {
        VectorSignatureChecker checker(v.msg);
        ScriptExecutionData execdata;
        execdata.m_extkey_leaf = true;
        execdata.m_validation_weight_left = EXTKEY_VALIDATION_WEIGHT_P521 - 1;
        execdata.m_validation_weight_left_init = true;
        std::vector<Bytes> stack{sig};
        ScriptError err;
        BOOST_CHECK(!EvalScript(stack, checksig, FLAGS, checker, SigVersion::WITNESS_V0, execdata, &err));
        BOOST_CHECK_EQUAL(err, SCRIPT_ERR_EXTKEY_VALIDATION_WEIGHT);
    }
    // 1-of-1 CHECKMULTISIG with a P-521 key (empty hint: no key skipped):
    // the signature is checked through the key-type dispatch.
    {
        VectorSignatureChecker checker(v.msg);
        const CScript multisig = CScript() << OP_1 << v.pubkey << OP_1 << OP_CHECKMULTISIG;
        EvalResult r = Eval({Bytes{}, sig}, multisig, checker, true, FLAGS);
        BOOST_CHECK(r.ok && r.top);
        BOOST_CHECK_EQUAL(checker.p521_calls, 1);
    }
}

BOOST_AUTO_TEST_CASE(p521_not_in_version_0_leaves)
{
    // Outside an extended-key leaf a P-521 key is an invalid secp256k1 key:
    // the P-521 check is never reached.
    const KnownAnswer v = GoodVector();
    const Bytes sig = WithHashType(v.sig);
    const CScript checksig = CScript() << v.pubkey << OP_CHECKSIG;
    VectorSignatureChecker checker(v.msg);
    EvalResult r = Eval({sig}, checksig, checker, /*extkey_leaf=*/false);
    BOOST_CHECK(!r.ok); // STRICTENC: not a secp256k1 key
    // Without encoding flags the ECDSA path is tried and fails (NULLFAIL is
    // always enforced in witness scripts); with an empty signature it is false.
    r = Eval({sig}, checksig, checker, false, SCRIPT_VERIFY_P2SH | SCRIPT_VERIFY_WITNESS);
    BOOST_CHECK(!r.ok && r.err == SCRIPT_ERR_NULLFAIL);
    BOOST_CHECK_EQUAL(checker.ecdsa_calls, 1);
    r = Eval({Bytes{}}, checksig, checker, false, SCRIPT_VERIFY_P2SH | SCRIPT_VERIFY_WITNESS);
    BOOST_CHECK(r.ok && !r.top);
    BOOST_CHECK_EQUAL(checker.p521_calls, 0);
}

BOOST_AUTO_TEST_SUITE_END()
