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
 *  P-521 ECDSA verification (key types 0x12/0x13 of extended-key leaves,
 *  doc/extkey-leaf.md).
 *
 *  Not a header in the usual sense: src/crypto/p521_fe64.c and p521_fe32.c
 *  include it once each, after including a fiat-crypto field implementation
 *  (src/crypto/fiat) and defining P521_FN(name), the name of the exported
 *  functions.  It only uses fiat's functions and to_bytes/from_bytes, so the
 *  same code runs on 64-bit and 32-bit limbs.
 *
 *  Verification handles public data only, so it runs in variable time:
 *  - field arithmetic modulo the Mersenne prime 2^521 - 1 (fiat-crypto,
 *    proven correct);
 *  - Jacobian coordinates with the a = -3 doubling formula;
 *  - u1*G + u2*Q in one pass (Strauss-Shamir) with wNAF digits: window 8
 *    for G (precomputed table, src/crypto/p521_tables.h), window 5 for Q;
 *  - the x(R) = r (mod n) check without an inversion: x(R) = X/Z^2 is in
 *    [0, p) and n < p < 2n, so x(R) mod n = r means X = r*Z^2 or, only if
 *    r < p - n, X = (r + n)*Z^2;
 *  - scalars modulo n on 32-bit limbs (portable): Montgomery products and a
 *    binary extended Euclid inversion.
 *  Exceptional cases of point addition (equal or opposite points, the point
 *  at infinity) are handled explicitly, since an attacker chooses the key
 *  and the signature.  No heap, no global state: thread-safe.
 */

#include <crypto/p521_tables.h>

#include <stdint.h>
#include <string.h>

#define P521_Q_WINDOW 5
#define P521_Q_TABLE_SIZE (1 << (P521_Q_WINDOW - 2))
/* the wNAF of a scalar < 2^521 has at most 522 digits */
#define P521_WNAF_MAX 530

/* ------------------------------------------------------------------------ */
/* Field elements modulo p = 2^521 - 1, always kept with fiat's tight bounds  */
/* (outputs of carry_* and carry); tight elements are valid loose inputs.     */

typedef fiat_p521_tight_field_element p521_fe;

static void fe_mul(p521_fe r, const p521_fe a, const p521_fe b) { fiat_p521_carry_mul(r, a, b); }
static void fe_sqr(p521_fe r, const p521_fe a) { fiat_p521_carry_square(r, a); }

static void fe_add(p521_fe r, const p521_fe a, const p521_fe b)
{
    fiat_p521_loose_field_element t;
    fiat_p521_add(t, a, b);
    fiat_p521_carry(r, t);
}

static void fe_sub(p521_fe r, const p521_fe a, const p521_fe b)
{
    fiat_p521_loose_field_element t;
    fiat_p521_sub(t, a, b);
    fiat_p521_carry(r, t);
}

static void fe_neg(p521_fe r, const p521_fe a)
{
    fiat_p521_loose_field_element t;
    fiat_p521_opp(t, a);
    fiat_p521_carry(r, t);
}

/* From 66 bytes little-endian; requires b[65] <= 1 (value < 2^521). */
static void fe_from_le(p521_fe r, const uint8_t b[66]) { fiat_p521_from_bytes(r, b); }
/* Canonical (fully reduced) 66 bytes little-endian. */
static void fe_to_le(uint8_t b[66], const p521_fe a) { fiat_p521_to_bytes(b, a); }

static void fe_set_small(p521_fe r, uint8_t v)
{
    uint8_t b[66];
    memset(b, 0, sizeof(b));
    b[0] = v;
    fe_from_le(r, b);
}

static int fe_is_zero(const p521_fe a)
{
    uint8_t b[66];
    unsigned acc = 0;
    int i;
    fe_to_le(b, a);
    for (i = 0; i < 66; ++i) acc |= b[i];
    return acc == 0;
}

static int fe_equal(const p521_fe a, const p521_fe b)
{
    p521_fe t;
    fe_sub(t, a, b);
    return fe_is_zero(t);
}

/* r = a^(2^n), n >= 1 */
static void fe_sqr_n(p521_fe r, const p521_fe a, int n)
{
    fe_sqr(r, a);
    while (--n > 0) fe_sqr(r, r);
}

/* ------------------------------------------------------------------------ */
/* Points                                                                    */

/* Affine point (never infinity). */
typedef struct {
    p521_fe x, y;
} p521_ge;

/* Jacobian point (X/Z^2, Y/Z^3), or the point at infinity. */
typedef struct {
    p521_fe x, y, z;
    int infinity;
} p521_gej;

static void gej_set_infinity(p521_gej* r)
{
    memset(r, 0, sizeof(*r));
    r->infinity = 1;
}

static void gej_set_ge(p521_gej* r, const p521_ge* a)
{
    memcpy(r->x, a->x, sizeof(p521_fe));
    memcpy(r->y, a->y, sizeof(p521_fe));
    fe_set_small(r->z, 1);
    r->infinity = 0;
}

/* r = 2a (dbl-2001-b, a = -3; r may alias a).  The group has prime order,
 * so no point other than infinity has y = 0. */
static void gej_double(p521_gej* r, const p521_gej* a)
{
    p521_fe delta, gamma, beta, alpha, t1, t2, x3, y3, z3;
    if (a->infinity) {
        gej_set_infinity(r);
        return;
    }
    fe_sqr(delta, a->z);          /* delta = Z^2 */
    fe_sqr(gamma, a->y);          /* gamma = Y^2 */
    fe_mul(beta, a->x, gamma);    /* beta = X*gamma */
    fe_sub(t1, a->x, delta);
    fe_add(t2, a->x, delta);
    fe_mul(t1, t1, t2);
    fe_add(alpha, t1, t1);
    fe_add(alpha, alpha, t1);     /* alpha = 3*(X - delta)*(X + delta) */
    fe_add(t1, beta, beta);
    fe_add(t1, t1, t1);           /* t1 = 4*beta */
    fe_add(t2, t1, t1);           /* t2 = 8*beta */
    fe_sqr(x3, alpha);
    fe_sub(x3, x3, t2);           /* X3 = alpha^2 - 8*beta */
    fe_add(z3, a->y, a->z);
    fe_sqr(z3, z3);
    fe_sub(z3, z3, gamma);
    fe_sub(z3, z3, delta);        /* Z3 = (Y + Z)^2 - gamma - delta */
    fe_sub(t1, t1, x3);
    fe_mul(t1, alpha, t1);        /* alpha*(4*beta - X3) */
    fe_sqr(t2, gamma);
    fe_add(t2, t2, t2);
    fe_add(t2, t2, t2);
    fe_add(t2, t2, t2);           /* 8*gamma^2 */
    fe_sub(y3, t1, t2);           /* Y3 */
    memcpy(r->x, x3, sizeof(p521_fe));
    memcpy(r->y, y3, sizeof(p521_fe));
    memcpy(r->z, z3, sizeof(p521_fe));
    r->infinity = 0;
}

/* Common tail of the additions: from U1, S1, H = U2 - U1 (non-zero),
 * R = S2 - S1 and Z3/H, writes the sum. */
static void gej_add_tail(p521_gej* r, const p521_fe u1, const p521_fe s1, const p521_fe h, const p521_fe rr, const p521_fe z3_over_h)
{
    p521_fe hh, hhh, v, x3, y3, z3, t;
    fe_sqr(hh, h);
    fe_mul(hhh, h, hh);
    fe_mul(v, u1, hh);
    fe_sqr(x3, rr);
    fe_sub(x3, x3, hhh);
    fe_sub(x3, x3, v);
    fe_sub(x3, x3, v);            /* X3 = R^2 - H^3 - 2*U1*H^2 */
    fe_sub(t, v, x3);
    fe_mul(y3, rr, t);
    fe_mul(t, s1, hhh);
    fe_sub(y3, y3, t);            /* Y3 = R*(U1*H^2 - X3) - S1*H^3 */
    fe_mul(z3, z3_over_h, h);     /* Z3 */
    memcpy(r->x, x3, sizeof(p521_fe));
    memcpy(r->y, y3, sizeof(p521_fe));
    memcpy(r->z, z3, sizeof(p521_fe));
    r->infinity = 0;
}

/* r = a + b, any inputs (r may alias a or b). */
static void gej_add(p521_gej* r, const p521_gej* a, const p521_gej* b)
{
    p521_fe z1z1, z2z2, u1, u2, s1, s2, h, rr, z1z2;
    if (a->infinity) {
        *r = *b;
        return;
    }
    if (b->infinity) {
        *r = *a;
        return;
    }
    fe_sqr(z1z1, a->z);
    fe_sqr(z2z2, b->z);
    fe_mul(u1, a->x, z2z2);       /* U1 = X1*Z2^2 */
    fe_mul(u2, b->x, z1z1);       /* U2 = X2*Z1^2 */
    fe_mul(s1, a->y, b->z);
    fe_mul(s1, s1, z2z2);         /* S1 = Y1*Z2^3 */
    fe_mul(s2, b->y, a->z);
    fe_mul(s2, s2, z1z1);         /* S2 = Y2*Z1^3 */
    fe_sub(h, u2, u1);
    fe_sub(rr, s2, s1);
    if (fe_is_zero(h)) {
        /* same x: a = b or a = -b */
        if (fe_is_zero(rr)) {
            gej_double(r, a);
        } else {
            gej_set_infinity(r);
        }
        return;
    }
    fe_mul(z1z2, a->z, b->z);
    gej_add_tail(r, u1, s1, h, rr, z1z2);
}

/* r = a + b with b affine (r may alias a). */
static void gej_add_ge(p521_gej* r, const p521_gej* a, const p521_ge* b)
{
    p521_fe z1z1, u2, s2, h, rr;
    if (a->infinity) {
        gej_set_ge(r, b);
        return;
    }
    fe_sqr(z1z1, a->z);
    fe_mul(u2, b->x, z1z1);       /* U2 = X2*Z1^2 (U1 = X1) */
    fe_mul(s2, b->y, a->z);
    fe_mul(s2, s2, z1z1);         /* S2 = Y2*Z1^3 (S1 = Y1) */
    fe_sub(h, u2, a->x);
    fe_sub(rr, s2, a->y);
    if (fe_is_zero(h)) {
        if (fe_is_zero(rr)) {
            gej_double(r, a);
        } else {
            gej_set_infinity(r);
        }
        return;
    }
    gej_add_tail(r, a->x, a->y, h, rr, a->z);
}

/* Entry i of the generator table: (2i + 1) G, negated if neg. */
static void ge_from_g_table(p521_ge* r, int i, int neg)
{
    fe_from_le(r->x, P521_G_TABLE[i][0]);
    fe_from_le(r->y, P521_G_TABLE[i][1]);
    if (neg) fe_neg(r->y, r->y);
}

/*
 *  Public key 0x12/0x13 || x (big-endian) to a point.  Fails if the tag is
 *  wrong, x >= p or x^3 - 3x + b is not a square.  The group has prime order
 *  (cofactor 1), so any point on the curve is a valid key.
 */
static int ge_decompress(p521_ge* r, const unsigned char pubkey[67])
{
    p521_fe x2, three, b, rhs, y, t;
    uint8_t le[66];
    const unsigned char tag = pubkey[0];
    int i;

    if (tag != 0x12 && tag != 0x13) return 0;
    /* x < p = 2^521 - 1: the top byte is 0, or 1 and not all the rest 0xff */
    if (pubkey[1] > 0x01) return 0;
    if (pubkey[1] == 0x01) {
        for (i = 2; i < 67 && pubkey[i] == 0xff; ++i) {}
        if (i == 67) return 0;
    }
    for (i = 0; i < 66; ++i) le[i] = pubkey[66 - i];
    fe_from_le(r->x, le);

    fe_sqr(x2, r->x);
    fe_set_small(three, 3);
    fe_sub(rhs, x2, three);
    fe_mul(rhs, rhs, r->x);
    fe_from_le(b, P521_B_LE);
    fe_add(rhs, rhs, b);          /* x^3 - 3x + b */

    /* p = 3 (mod 4): the square root candidate is rhs^((p + 1)/4) = rhs^(2^519) */
    fe_sqr_n(y, rhs, 519);
    fe_sqr(t, y);
    if (!fe_equal(t, rhs)) return 0;

    fe_to_le(le, y);
    if ((le[0] & 1) != (tag & 1)) {
        fe_neg(y, y);
        fe_to_le(le, y);
        if ((le[0] & 1) != (tag & 1)) return 0; /* y = 0: not on this curve */
    }
    memcpy(r->y, y, sizeof(p521_fe));
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Scalars: 17 x 32-bit limbs, least significant first.                      */

#define SL P521_SCALAR_LIMBS
typedef uint32_t p521_sc[SL];

static void sc_copy(p521_sc r, const p521_sc a) { memcpy(r, a, sizeof(p521_sc)); }

static void sc_set_small(p521_sc r, uint32_t v)
{
    memset(r, 0, sizeof(p521_sc));
    r[0] = v;
}

/* From len <= 68 bytes big-endian. */
static void sc_from_be(p521_sc r, const unsigned char* b, int len)
{
    int i;
    memset(r, 0, sizeof(p521_sc));
    for (i = 0; i < len; ++i) {
        const int pos = len - 1 - i; /* byte significance */
        r[pos / 4] |= (uint32_t)b[i] << (8 * (pos % 4));
    }
}

/* To 66 bytes little-endian (a < 2^528). */
static void sc_to_le66(uint8_t out[66], const p521_sc a)
{
    int i;
    for (i = 0; i < 66; ++i) out[i] = (uint8_t)(a[i / 4] >> (8 * (i % 4)));
}

static int sc_cmp(const p521_sc a, const p521_sc b)
{
    int i;
    for (i = SL - 1; i >= 0; --i) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

static int sc_is_zero(const p521_sc a)
{
    uint32_t acc = 0;
    int i;
    for (i = 0; i < SL; ++i) acc |= a[i];
    return acc == 0;
}

static int sc_is_one(const p521_sc a)
{
    uint32_t acc = a[0] ^ 1;
    int i;
    for (i = 1; i < SL; ++i) acc |= a[i];
    return acc == 0;
}

/* r = a + b, returns the carry */
static uint32_t sc_add(p521_sc r, const p521_sc a, const p521_sc b)
{
    uint64_t c = 0;
    int i;
    for (i = 0; i < SL; ++i) {
        c += (uint64_t)a[i] + b[i];
        r[i] = (uint32_t)c;
        c >>= 32;
    }
    return (uint32_t)c;
}

/* r = a - b, returns the borrow */
static uint32_t sc_sub(p521_sc r, const p521_sc a, const p521_sc b)
{
    uint32_t borrow = 0;
    int i;
    for (i = 0; i < SL; ++i) {
        const uint64_t d = (uint64_t)a[i] - b[i] - borrow;
        r[i] = (uint32_t)d;
        borrow = (uint32_t)(d >> 63);
    }
    return borrow;
}

static void sc_add_small(p521_sc r, uint32_t v)
{
    uint64_t c = v;
    int i;
    for (i = 0; i < SL && c; ++i) {
        c += r[i];
        r[i] = (uint32_t)c;
        c >>= 32;
    }
}

/* requires r >= v */
static void sc_sub_small(p521_sc r, uint32_t v)
{
    uint32_t borrow = v;
    int i;
    for (i = 0; i < SL && borrow; ++i) {
        const uint64_t d = (uint64_t)r[i] - borrow;
        r[i] = (uint32_t)d;
        borrow = (uint32_t)(d >> 63);
    }
}

/* r >>= 1, shifting top_bit in at the top */
static void sc_shr1(p521_sc r, uint32_t top_bit)
{
    int i;
    for (i = 0; i < SL - 1; ++i) r[i] = (r[i] >> 1) | (r[i + 1] << 31);
    r[SL - 1] = (r[SL - 1] >> 1) | (top_bit << 31);
}

/* x = x/2 mod n, for x < n */
static void sc_half_mod_n(p521_sc x)
{
    uint32_t carry = 0;
    if (x[0] & 1) carry = sc_add(x, x, P521_N); /* x + n < 2^522: carry is 0 */
    sc_shr1(x, carry);
}

/* r = a - b mod n, for a, b < n */
static void sc_sub_mod_n(p521_sc r, const p521_sc a, const p521_sc b)
{
    if (sc_sub(r, a, b)) sc_add(r, r, P521_N);
}

/* r = a^-1 mod n for 1 <= a < n (binary extended Euclid, variable time).
 * Invariants: x1*a = u and x2*a = v (mod n), gcd(u, v) = 1. */
static int sc_inverse(p521_sc r, const p521_sc a)
{
    p521_sc u, v, x1, x2;
    if (sc_is_zero(a) || sc_cmp(a, P521_N) >= 0) return 0;
    sc_copy(u, a);
    sc_copy(v, P521_N);
    sc_set_small(x1, 1);
    sc_set_small(x2, 0);
    while (!sc_is_one(u) && !sc_is_one(v)) {
        /* u and v are never 0 here: both odd and coprime, and not both 1 */
        while (!(u[0] & 1)) {
            sc_shr1(u, 0);
            sc_half_mod_n(x1);
        }
        while (!(v[0] & 1)) {
            sc_shr1(v, 0);
            sc_half_mod_n(x2);
        }
        if (sc_cmp(u, v) >= 0) {
            sc_sub(u, u, v);
            sc_sub_mod_n(x1, x1, x2);
        } else {
            sc_sub(v, v, u);
            sc_sub_mod_n(x2, x2, x1);
        }
    }
    sc_copy(r, sc_is_one(u) ? x1 : x2);
    return 1;
}

/* r = a*b/2^544 mod n for a, b < n (Montgomery product, CIOS). */
static void sc_mont_mul(p521_sc r, const p521_sc a, const p521_sc b)
{
    uint32_t t[SL + 2];
    int i, j;
    memset(t, 0, sizeof(t));
    for (i = 0; i < SL; ++i) {
        uint64_t c = 0;
        uint32_t m;
        for (j = 0; j < SL; ++j) {
            c += (uint64_t)t[j] + (uint64_t)a[j] * b[i];
            t[j] = (uint32_t)c;
            c >>= 32;
        }
        c += t[SL];
        t[SL] = (uint32_t)c;
        t[SL + 1] = (uint32_t)(c >> 32);

        m = t[0] * P521_N0INV;
        c = ((uint64_t)t[0] + (uint64_t)m * P521_N[0]) >> 32;
        for (j = 1; j < SL; ++j) {
            c += (uint64_t)t[j] + (uint64_t)m * P521_N[j];
            t[j - 1] = (uint32_t)c;
            c >>= 32;
        }
        c += t[SL];
        t[SL - 1] = (uint32_t)c;
        t[SL] = t[SL + 1] + (uint32_t)(c >> 32);
        t[SL + 1] = 0;
    }
    /* t < 2n */
    if (t[SL] != 0 || sc_cmp(t, P521_N) >= 0) sc_sub(t, t, P521_N);
    sc_copy(r, t);
}

/* r = a*b mod n for a, b < n */
static void sc_mul_mod_n(p521_sc r, const p521_sc a, const p521_sc b)
{
    p521_sc t;
    sc_mont_mul(t, a, b);
    sc_mont_mul(r, t, P521_N_RR);
}

/* Width-w NAF of a: digits zero or odd in (-2^(w-1), 2^(w-1)), at least w-1
 * zeros after each non-zero one.  Returns the number of digits, or -1 if
 * they do not fit (impossible for a < 2^521). */
static int sc_wnaf(int* wnaf, int len, const p521_sc a, int w)
{
    p521_sc k;
    int i = 0;
    memset(wnaf, 0, (size_t)len * sizeof(int));
    sc_copy(k, a);
    while (!sc_is_zero(k)) {
        if (i >= len) return -1;
        if (k[0] & 1) {
            int d = (int)(k[0] & ((1u << w) - 1));
            if (d >= (1 << (w - 1))) d -= (1 << w);
            wnaf[i] = d;
            if (d > 0) {
                sc_sub_small(k, (uint32_t)d);
            } else {
                sc_add_small(k, (uint32_t)-d);
            }
        }
        sc_shr1(k, 0);
        ++i;
    }
    return i;
}

/* r = u1*G + u2*q (u1, u2 < n; q any point).  Returns 0 on internal error. */
static int ecmult(p521_gej* r, const p521_sc u1, const p521_gej* q, const p521_sc u2)
{
    int naf1[P521_WNAF_MAX], naf2[P521_WNAF_MAX];
    p521_gej qtab[P521_Q_TABLE_SIZE], q2, t;
    p521_ge g;
    int len1, len2, len, i;

    len1 = sc_wnaf(naf1, P521_WNAF_MAX, u1, P521_G_WINDOW);
    len2 = sc_wnaf(naf2, P521_WNAF_MAX, u2, P521_Q_WINDOW);
    if (len1 < 0 || len2 < 0) return 0;

    /* odd multiples q, 3q, ..., 15q */
    qtab[0] = *q;
    gej_double(&q2, q);
    for (i = 1; i < P521_Q_TABLE_SIZE; ++i) gej_add(&qtab[i], &qtab[i - 1], &q2);

    gej_set_infinity(r);
    len = len1 > len2 ? len1 : len2;
    for (i = len - 1; i >= 0; --i) {
        int d;
        gej_double(r, r);
        d = naf1[i];
        if (d != 0) {
            ge_from_g_table(&g, ((d < 0 ? -d : d) - 1) / 2, d < 0);
            gej_add_ge(r, r, &g);
        }
        d = naf2[i];
        if (d != 0) {
            t = qtab[((d < 0 ? -d : d) - 1) / 2];
            if (d < 0) fe_neg(t.y, t.y);
            gej_add(r, r, &t);
        }
    }
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Verification                                                              */

int P521_FN(verify_digest)(const unsigned char pubkey[67], const unsigned char sig[132], const unsigned char digest[64])
{
    p521_ge q;
    p521_gej qj, rj;
    p521_sc r, s, e, w, u1, u2, rn;
    p521_fe zz, xr, t;
    uint8_t le[66];

    if (!ge_decompress(&q, pubkey)) return 0;

    sc_from_be(r, sig, 66);
    sc_from_be(s, sig + 66, 66);
    if (sc_is_zero(r) || sc_cmp(r, P521_N) >= 0) return 0;
    /* 1 <= s <= floor(n/2): low S, which implies s < n */
    if (sc_is_zero(s) || sc_cmp(s, P521_N_HALF) > 0) return 0;

    /* e = SHA-512(msg): 512 bits < n, no truncation or reduction */
    sc_from_be(e, digest, 64);

    if (!sc_inverse(w, s)) return 0;
    sc_mul_mod_n(u1, e, w);
    sc_mul_mod_n(u2, r, w);

    gej_set_ge(&qj, &q);
    if (!ecmult(&rj, u1, &qj, u2)) return 0;
    if (rj.infinity) return 0;

    /* x(R) mod n == r, with x(R) = X/Z^2 in [0, p) and n < p < 2n */
    fe_sqr(zz, rj.z);
    sc_to_le66(le, r);
    fe_from_le(xr, le);
    fe_mul(t, xr, zz);
    if (fe_equal(t, rj.x)) return 1;
    if (sc_cmp(r, P521_P_MINUS_N) < 0) {
        sc_add(rn, r, P521_N); /* r + n < p */
        sc_to_le66(le, rn);
        fe_from_le(xr, le);
        fe_mul(t, xr, zz);
        if (fe_equal(t, rj.x)) return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Self-test of the internals, for p521_tests.  Returns 0, or the number of   */
/* the first failing check.                                                  */

static int gej_equal(const p521_gej* a, const p521_gej* b)
{
    p521_fe z1z1, z2z2, l, rgt;
    if (a->infinity || b->infinity) return a->infinity && b->infinity;
    fe_sqr(z1z1, a->z);
    fe_sqr(z2z2, b->z);
    fe_mul(l, a->x, z2z2);
    fe_mul(rgt, b->x, z1z1);
    if (!fe_equal(l, rgt)) return 0;
    fe_mul(l, a->y, z2z2);
    fe_mul(l, l, b->z);
    fe_mul(rgt, b->y, z1z1);
    fe_mul(rgt, rgt, a->z);
    return fe_equal(l, rgt);
}

static int ge_on_curve(const p521_ge* a)
{
    p521_fe lhs, rhs, three, b;
    fe_sqr(lhs, a->y);
    fe_sqr(rhs, a->x);
    fe_set_small(three, 3);
    fe_sub(rhs, rhs, three);
    fe_mul(rhs, rhs, a->x);
    fe_from_le(b, P521_B_LE);
    fe_add(rhs, rhs, b);
    return fe_equal(lhs, rhs);
}

/* The same point with Z multiplied by lambda (another representation). */
static void gej_rescale(p521_gej* r, const p521_gej* a, const p521_fe lambda)
{
    p521_fe l2, l3;
    fe_sqr(l2, lambda);
    fe_mul(l3, l2, lambda);
    fe_mul(r->x, a->x, l2);
    fe_mul(r->y, a->y, l3);
    fe_mul(r->z, a->z, lambda);
    r->infinity = a->infinity;
}

static uint64_t p521_splitmix64(uint64_t* state)
{
    uint64_t z = (*state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

int P521_FN(selftest)(void)
{
    p521_gej g, g2, acc, a, b, c, inf;
    p521_ge ge, ge2, back;
    p521_sc k1, k2, inv, one, t;
    p521_fe lambda;
    uint8_t le[66];
    unsigned char pubkey[67];
    uint64_t state = 0x5eed;
    int i, j;

    gej_set_infinity(&inf);
    ge_from_g_table(&ge, 0, 0);
    gej_set_ge(&g, &ge);
    gej_double(&g2, &g);

    /* 1: table entries are on the curve and equal (2i + 1) G computed by full
     *    additions; 2: and by mixed additions. */
    acc = g;
    for (i = 0; i < P521_G_TABLE_SIZE; ++i) {
        ge_from_g_table(&ge, i, 0);
        if (!ge_on_curve(&ge)) return 1;
        gej_set_ge(&a, &ge);
        if (!gej_equal(&acc, &a)) return 1;
        if (i > 0) {
            ge_from_g_table(&ge2, i - 1, 0);
            gej_add_ge(&b, &g2, &ge2);
            if (!gej_equal(&b, &a)) return 2;
        }
        gej_add(&acc, &acc, &g2);
    }

    /* 3: exceptional additions, with 3G in non-trivial representations */
    ge_from_g_table(&ge, 1, 0);        /* 3G */
    ge_from_g_table(&ge2, 1, 1);       /* -3G */
    gej_add(&a, &g, &g2);              /* 3G, Z != 1 */
    fe_from_le(lambda, P521_G_TABLE[5][0]);
    gej_rescale(&b, &a, lambda);       /* 3G, another Z */
    gej_double(&c, &a);                /* 6G */
    gej_add(&acc, &a, &b);
    if (!gej_equal(&acc, &c)) return 3;            /* P + P */
    fe_neg(b.y, b.y);
    gej_add(&acc, &a, &b);
    if (!acc.infinity) return 3;                    /* P + (-P) */
    gej_add_ge(&acc, &a, &ge);
    if (!gej_equal(&acc, &c)) return 3;            /* mixed P + P */
    gej_add_ge(&acc, &a, &ge2);
    if (!acc.infinity) return 3;                    /* mixed P + (-P) */
    gej_add(&acc, &inf, &a);
    if (!gej_equal(&acc, &a)) return 3;
    gej_add(&acc, &a, &inf);
    if (!gej_equal(&acc, &a)) return 3;
    gej_add(&acc, &inf, &inf);
    if (!acc.infinity) return 3;
    gej_double(&acc, &inf);
    if (!acc.infinity) return 3;
    gej_add_ge(&acc, &inf, &ge);
    gej_set_ge(&b, &ge);
    if (!gej_equal(&acc, &b)) return 3;
    if (gej_equal(&a, &c) || gej_equal(&a, &inf)) return 3; /* gej_equal itself */

    /* 4: double-scalar multiplication with q = G */
    sc_copy(k1, P521_N);
    sc_sub_small(k1, 1);               /* n - 1 */
    sc_set_small(k2, 0);
    b = g;
    fe_neg(b.y, b.y);                  /* -G */
    if (!ecmult(&acc, k1, &g, k2) || !gej_equal(&acc, &b)) return 4;
    if (!ecmult(&acc, k2, &g, k1) || !gej_equal(&acc, &b)) return 4;
    sc_set_small(k1, 1);
    if (!ecmult(&acc, k1, &g, k1) || !gej_equal(&acc, &g2)) return 4; /* G + G */
    sc_copy(k1, P521_N_HALF);
    sc_copy(k2, P521_N_HALF);
    sc_add_small(k2, 1);               /* k1 + k2 = n */
    if (!ecmult(&acc, k1, &g, k2) || !acc.infinity) return 4;
    if (!ecmult(&acc, k2, &g, k1) || !acc.infinity) return 4;
    sc_set_small(k1, 7);
    sc_set_small(k2, 5);
    ge_from_g_table(&ge, 3, 0);        /* 7G */
    gej_set_ge(&b, &ge);
    if (!ecmult(&acc, k1, &inf, k2) || !gej_equal(&acc, &b)) return 4;
    /* u1*G + u2*G = (u1 + u2) G for scalars of many lengths */
    for (i = 0; i < 8; ++i) {
        for (j = 0; j < SL; ++j) k1[j] = (uint32_t)p521_splitmix64(&state);
        k1[SL - 1] &= 0xff >> i;       /* < 2^520 < n/2 */
        for (j = SL - 1 - 2 * i; j < SL; ++j) k1[j] = 0;
        sc_set_small(k2, (uint32_t)(p521_splitmix64(&state) & 0x7f) * 2 + 1);
        if (!ecmult(&acc, k1, &g, k2)) return 4;
        sc_add(t, k1, k2);
        sc_set_small(k2, 0);
        if (!ecmult(&a, t, &g, k2) || !gej_equal(&acc, &a)) return 4;
    }

    /* 5: scalar inverses and products */
    sc_set_small(one, 1);
    for (i = 0; i < 40; ++i) {
        switch (i) {
        case 0: sc_set_small(k1, 1); break;
        case 1: sc_set_small(k1, 2); break;
        case 2: sc_copy(k1, P521_N); sc_sub_small(k1, 1); break;
        case 3: sc_copy(k1, P521_N_HALF); break;
        case 4: sc_copy(k1, P521_P_MINUS_N); break;
        default:
            for (j = 0; j < SL; ++j) k1[j] = (uint32_t)p521_splitmix64(&state);
            k1[SL - 1] &= 0x1;
            if (sc_is_zero(k1) || sc_cmp(k1, P521_N) >= 0) continue;
        }
        if (!sc_inverse(inv, k1)) return 5;
        sc_mul_mod_n(t, k1, inv);
        if (!sc_is_one(t)) return 5;
        sc_mul_mod_n(t, k1, one);
        if (sc_cmp(t, k1) != 0) return 5;
    }
    sc_set_small(k1, 2);
    if (!sc_inverse(inv, k1)) return 5;
    sc_copy(t, P521_N);
    sc_add_small(t, 1);
    sc_shr1(t, 0);                     /* 1/2 = (n + 1)/2 */
    if (sc_cmp(inv, t) != 0) return 5;
    sc_set_small(k1, 0);
    if (sc_inverse(inv, k1)) return 5;
    if (sc_inverse(inv, P521_N)) return 5;

    /* 6: decompression of table points, both parities */
    for (i = 0; i < P521_G_TABLE_SIZE; i += 7) {
        ge_from_g_table(&ge, i, (i / 7) & 1);
        fe_to_le(le, ge.y);
        pubkey[0] = (unsigned char)(0x12 | (le[0] & 1));
        fe_to_le(le, ge.x);
        for (j = 0; j < 66; ++j) pubkey[1 + j] = le[65 - j];
        if (!ge_decompress(&back, pubkey)) return 6;
        if (!fe_equal(back.x, ge.x) || !fe_equal(back.y, ge.y)) return 6;
        pubkey[0] ^= 1;
        if (!ge_decompress(&back, pubkey)) return 6;
        fe_add(lambda, back.y, ge.y);
        if (!fe_is_zero(lambda)) return 6;
    }

    return 0;
}

#undef SL
