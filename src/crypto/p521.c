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
 *  freicoin_p521_verify (crypto/p521.h): SHA-512 of the message, then the
 *  verifier of p521_impl.h on the widest field limbs the compiler supports.
 *
 *  Also the libecc reference implementation (freicoin_p521_verify_libecc),
 *  kept for tests and benchmarks.  This file is compiled as part of
 *  libecc.la with the same configuration defines as the library itself
 *  (src/Makefile.libecc.include): only secp521r1, SHA-512 and ECDSA are
 *  compiled in.  Consensus uses libecc's SHA-512 only.
 */

#include <crypto/p521.h>
#include <crypto/p521_internal.h>

#include <libecc/libsig.h>
#include <libecc/external_deps/rand.h>
#include <libecc/utils/utils_rand.h>
#include <libecc/fp/fp_sqrt.h>

#include <string.h>

#if !defined(WITH_CURVE_SECP521R1) || !defined(WITH_HASH_SHA512) || !defined(WITH_SIG_ECDSA)
#error "libecc must be built with secp521r1, SHA-512 and ECDSA (src/Makefile.libecc.include)"
#endif

#define P521_FIELD_BYTES 66

/* floor(n / 2) for the secp521r1 group order n, big-endian. */
static const unsigned char P521_HALF_ORDER[P521_FIELD_BYTES] = {
    0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xfd, 0x28, 0xc3, 0x43, 0xc1, 0xdf, 0x97, 0xcb, 0x35, 0xbf, 0xe6,
    0x00, 0xa4, 0x7b, 0x84, 0xd2, 0xe8, 0x1d, 0xda, 0xe4, 0xdc, 0x44,
    0xce, 0x23, 0xd7, 0x5d, 0xb7, 0xdb, 0x8f, 0x48, 0x9c, 0x32, 0x04,
};

/*
 *  libecc asks for random bytes to blind its scalar multiplications, also
 *  when verifying.  Verification only handles public data, so blinding buys
 *  nothing here, and a random source that can fail (libecc's default opens
 *  /dev/urandom on every call) must never turn a valid signature invalid in
 *  consensus code.  This replacement is deterministic, stateless and cannot
 *  fail; the result of a verification does not depend on these bytes.
 *
 *  This makes the library unfit for signing.  The node only verifies.
 */
int get_random(unsigned char *buf, u16 len)
{
    uint64_t state = 0x6a09e667f3bcc908ULL ^ (uint64_t)len;
    u16 i;
    for (i = 0; i < len; i = (u16)(i + 8)) {
        /* splitmix64 */
        uint64_t z;
        state += 0x9e3779b97f4a7c15ULL;
        z = state;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        z ^= z >> 31;
        memcpy(buf + i, &z, (len - i) < 8 ? (size_t)(len - i) : 8);
    }
    return 0;
}

/*
 *  libecc also masks some big-number operations with "unsafe" random bytes
 *  (upstream: a global LCG state in utils/utils_rand.c, which would be a data
 *  race between script verification threads).  Same replacement.
 */
int get_unsafe_random(unsigned char *buf, u16 len)
{
    return get_random(buf, len);
}

/* Big-endian comparison of two byte strings of the same length. */
static int be_cmp(const unsigned char *a, const unsigned char *b, size_t len)
{
    size_t i;
    for (i = 0; i < len; ++i) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

/*
 *  Recover y from x and the parity tag: y^2 = x^3 + a*x + b.  Writes x || y
 *  (132 bytes) to aff.  Fails if x >= p or x^3 + a*x + b is not a square.
 */
static int p521_decompress(const ec_params *params, const unsigned char pubkey[FREICOIN_P521_PUBKEY_SIZE], unsigned char aff[2 * P521_FIELD_BYTES])
{
    fp x, rhs, y1, y2;
    int ret;
    const unsigned char tag = pubkey[0];
    unsigned char *y_out = aff + P521_FIELD_BYTES;
    x.magic = rhs.magic = y1.magic = y2.magic = WORD(0);

    MUST_HAVE((tag == FREICOIN_P521_TAG_EVEN) || (tag == FREICOIN_P521_TAG_ODD), ret, err);

    /* fp_init_from_buf refuses x >= p */
    ret = fp_init_from_buf(&x, &(params->ec_fp), pubkey + 1, P521_FIELD_BYTES); EG(ret, err);
    ret = fp_init(&rhs, &(params->ec_fp)); EG(ret, err);
    ret = fp_init(&y1, &(params->ec_fp)); EG(ret, err);
    ret = fp_init(&y2, &(params->ec_fp)); EG(ret, err);

    ret = fp_sqr(&rhs, &x); EG(ret, err);                           /* x^2 */
    ret = fp_add(&rhs, &rhs, &(params->ec_curve.a)); EG(ret, err);  /* x^2 + a */
    ret = fp_mul(&rhs, &rhs, &x); EG(ret, err);                     /* x^3 + a*x */
    ret = fp_add(&rhs, &rhs, &(params->ec_curve.b)); EG(ret, err);  /* x^3 + a*x + b */

    /* fails if rhs is not a square, i.e. no point has this x */
    ret = fp_sqrt(&y1, &y2, &rhs); EG(ret, err);

    ret = fp_export_to_buf(aff, P521_FIELD_BYTES, &x); EG(ret, err);
    ret = fp_export_to_buf(y_out, P521_FIELD_BYTES, &y1); EG(ret, err);
    /* y1 and y2 = p - y1 have opposite parities: p is odd and y != 0 (the
     * group has prime order, so no point of order 2) */
    if ((y_out[P521_FIELD_BYTES - 1] & 1) != (tag & 1)) {
        ret = fp_export_to_buf(y_out, P521_FIELD_BYTES, &y2); EG(ret, err);
    }
    ret = ((y_out[P521_FIELD_BYTES - 1] & 1) == (tag & 1)) ? 0 : -1;

err:
    fp_uninit(&x);
    fp_uninit(&rhs);
    fp_uninit(&y1);
    fp_uninit(&y2);
    return ret;
}

int freicoin_p521_verify_libecc(const unsigned char pubkey[FREICOIN_P521_PUBKEY_SIZE],
                                const unsigned char sig[FREICOIN_P521_SIGNATURE_SIZE],
                                const unsigned char *msg, size_t msglen)
{
    ec_params params;
    ec_pub_key pub;
    unsigned char aff[2 * P521_FIELD_BYTES];
    int ret;

    if (pubkey == NULL || sig == NULL || (msg == NULL && msglen != 0)) return 0;
    if (msglen > 0xffffffffUL) return 0;

    /* Low S (consensus): s <= floor(n/2).  The range 1 <= r, s < n is checked
     * by the ECDSA verification below. */
    if (be_cmp(sig + P521_FIELD_BYTES, P521_HALF_ORDER, P521_FIELD_BYTES) > 0) return 0;

    ret = import_params(&params, &secp521r1_str_params); EG(ret, err);
    ret = p521_decompress(&params, pubkey, aff); EG(ret, err);
    /* checks that (x, y) is on the curve; the cofactor of secp521r1 is 1 */
    ret = ec_pub_key_import_from_aff_buf(&pub, &params, aff, (u8)sizeof(aff), ECDSA); EG(ret, err);
    ret = ec_verify(sig, FREICOIN_P521_SIGNATURE_SIZE, &pub, msg, (u32)msglen, ECDSA, SHA512, NULL, 0);

err:
    return ret == 0 ? 1 : 0;
}

int freicoin_p521_sha512(const unsigned char *msg, size_t msglen, unsigned char digest[FREICOIN_P521_DIGEST_SIZE])
{
    sha512_context ctx;
    if (msg == NULL && msglen != 0) return 0;
    if (sha512_init(&ctx)) return 0;
    while (msglen > 0) {
        const u32 chunk = msglen > 0x40000000UL ? 0x40000000UL : (u32)msglen;
        if (sha512_update(&ctx, msg, chunk)) return 0;
        msg += chunk;
        msglen -= chunk;
    }
    return sha512_final(&ctx, digest) == 0;
}

int freicoin_p521_verify(const unsigned char pubkey[FREICOIN_P521_PUBKEY_SIZE],
                         const unsigned char sig[FREICOIN_P521_SIGNATURE_SIZE],
                         const unsigned char *msg, size_t msglen)
{
    unsigned char digest[FREICOIN_P521_DIGEST_SIZE];
    if (pubkey == NULL || sig == NULL) return 0;
    if (!freicoin_p521_sha512(msg, msglen, digest)) return 0;
    return freicoin_p521_verify_digest_fe64(pubkey, sig, digest);
}
