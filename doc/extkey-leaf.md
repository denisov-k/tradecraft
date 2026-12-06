# Extended-key leaves (witness v0 leaf version 0x01)

Status: **prototype scaffold, regtest only** (`-testactivationheight=extkey@N`). Never active on
main, test or signet. It exists so that a replacement for secp256k1 — expected to follow Bitcoin's
coming proposal (a P-521 option plus a conservative post-quantum scheme) — can be added to
Freicoin as *key types* without new opcodes or address types.

## Where it lives

A witness v0 program (20 or 32 bytes) commits to a Merkle tree of leaves; every leaf starts with a
version byte (`VerifyWitnessProgram` in `src/script/interpreter.cpp`). Version `0x00` runs the rest
of the leaf as a v0 witness script; other versions have spent unconditionally so far (reserved for
soft forks, non-standard by policy). With `SCRIPT_VERIFY_EXTKEY_LEAF` this change gives meaning
to version `0x01`. Addresses and output scripts do not change.

## Rules of a 0x01 leaf

A `0x01` leaf runs exactly like a `0x00` leaf (`SigVersion::WITNESS_V0`: same opcodes, limits,
`lock_height` handling), except for signature checks (`OP_CHECKSIG`, `OP_CHECKSIGVERIFY`,
`OP_CHECKMULTISIG`, `OP_CHECKMULTISIGVERIFY`):

1. **Key type.** The first byte of the public key selects the algorithm:

   | First byte | Key type | Key | Signature |
   |---|---|---|---|
   | `0x02`, `0x03` | secp256k1, compressed | 33 B | strict DER ECDSA + sighash byte |
   | `0x12`, `0x13` | P-521 (secp521r1) ECDSA | 67 B | 132 B `r ‖ s` + sighash byte |
   | anything else | reserved | — | — |

   Planned, not implemented: a Schnorr-over-P-521 code if Bitcoin goes that way, and
   post-quantum schemes, one code per parameter set.
2. **Reserved key types** pass any non-empty signature (a later soft fork defines them) and are
   refused by policy (`SCRIPT_VERIFY_DISCOURAGE_UPGRADABLE_PUBKEYTYPE`). An empty public key
   fails the script.
3. **Empty signature** is a failed check (false), as today. A failing non-empty signature fails
   the script in `OP_CHECKSIG` (NULLFAIL); `OP_CHECKMULTISIG` keeps its own rules (MULTISIG_HINT,
   NULLFAIL on cleanup).
4. **What is signed.** The usual witness v0 signature hash (amount, refheight, `lock_height`),
   with the script code prefixed by the leaf version byte `0x01`, so a signature for one leaf
   version never verifies in another.
5. **P-521 (`0x12`/`0x13`).** Defined by the regtest prototype; to be re-checked against
   Bitcoin's P-521 proposal once it is public.
   - Key: tag `0x12` (y even) or `0x13` (y odd), then the 66-byte big-endian x (SEC1 compressed
     form with our own tag bytes). Any other size fails the script (`SCRIPT_ERR_PUBKEYTYPE`). A
     key with x ≥ p or x not on the curve is a failed check: false with an empty signature,
     script failure (NULLFAIL) with a non-empty one.
   - Signature: 132 bytes `r ‖ s`, 66 bytes each, big-endian (IEEE P1363), then the sighash
     type byte (STRICTENC rules as for secp256k1). 1 ≤ r, s < n and **low S** (s ≤ ⌊n/2⌋) by
     consensus. A non-empty signature of another size, out of range or with a high S is a
     failed check like any invalid signature.
   - Message: the 32-byte signature hash of rule 4, hashed with SHA-512 (FIPS 186-5 pairs
     SHA-512 with P-521; 512 bits < 521, so no truncation).
   - Validation weight 450 per check with a non-empty signature: 50 (a secp256k1 check) times
     the measured ratio of verification times, about 9 (see *Benchmark*). A P-521 signature
     adds only 133 bytes of witness, so a script with one P-521 check needs about 200 more
     bytes of witness to pay for it, e.g. `OP_2DROP <P-521 key> OP_CHECKSIG` with two
     133-byte padding items (a spend of about 530 bytes of witness, ~130 vbytes).
   - Code: `EvalChecksigExtKey` dispatches to `BaseSignatureChecker::CheckP521Signature`
     (`GenericTransactionSignatureChecker` computes the sighash as for ECDSA, then calls
     `freicoin_p521_verify`). The ECDSA path of legacy and `0x00` scripts is untouched. No
     signature cache yet.
6. **Validation weight.** Like tapscript: each input starts with a budget of
   `50 + serialized size of its witness`, and every executed check with a non-empty signature
   deducts its key type's cost (secp256k1 and reserved types: 50; P-521: 450). Going below zero fails the
   input (`SCRIPT_ERR_EXTKEY_VALIDATION_WEIGHT`). Heavier algorithms will get higher costs; their
   large signatures pay for them.

Mixed key types in one script are allowed, so hybrids are ordinary scripts, e.g.
`<secp256k1 key> OP_CHECKSIGVERIFY <post-quantum key> OP_CHECKSIG`, and so are wallets that commit
an extra, unrevealed post-quantum leaf in every address next to the everyday one.

## Policy

Before activation a `0x01` leaf stays non-standard (unknown leaf version). From the block that
activates it, the mempool checks spends with `SCRIPT_VERIFY_EXTKEY_LEAF`. Witness stack items of
a `0x01` leaf may be up to 133 bytes (`MAX_STANDARD_EXTKEY_STACK_ITEM_SIZE`, one P-521 signature)
instead of the 80 bytes of P2WSH.

## Library

`freicoin_p521_verify` (`src/crypto/p521.h`, the only function the rest of the code sees) is our
own variable-time verifier, `src/crypto/p521_impl.h` (about 800 lines of C with its self-test): verification only
handles public data, so it needs none of the constant-time machinery of a signing library.

- Field arithmetic modulo 2^521 − 1 from [fiat-crypto](https://github.com/mit-plv/fiat-crypto)
  (`src/crypto/fiat`, MIT, generated code proven correct in Coq), 9 × 64-bit limbs, or
  19 × 32-bit limbs where the compiler has no 128-bit integers. Both builds are compiled and
  tested everywhere.
- Jacobian coordinates, a = −3 doubling; u1·G + u2·Q in one pass (Strauss–Shamir) with wNAF
  digits, window 8 for G (64 precomputed affine points, `src/crypto/p521_tables.h`, generated by
  `contrib/testgen/gen_p521_tables.py`) and 5 for Q. Equal and opposite points and the point at
  infinity are handled explicitly in every addition.
- No inversion in the final check: x(R) = X/Z² and n < p < 2n, so x(R) ≡ r (mod n) iff
  X = r·Z², or X = (r + n)·Z² when r < p − n.
- Scalars modulo n on portable 32-bit limbs: Montgomery products, binary extended Euclid for
  s⁻¹.

SHA-512 comes from a vendored subset of ANSSI libecc v0.9.7 (BSD license), `src/libecc`, built
with only secp521r1, SHA-512 and ECDSA (`src/Makefile.libecc.include`;
`src/libecc/README.freicoin.md`). libecc's own ECDSA verification
(`freicoin_p521_verify_libecc`, `src/crypto/p521_internal.h`) is kept as an independent,
slow reference for the tests, the fuzz target and the benchmark; its random source is replaced
by a deterministic one. No OpenSSL. The implementation can be swapped (e.g. for Bitcoin's) by
replacing `freicoin_p521_verify` in `src/crypto/p521.c`.

**Review status:** written for the regtest prototype. The field code is verified upstream; the
point formulas, wNAF, scalar arithmetic and the r + n check are ours and covered by the tests
below, but have had no independent review. That review is needed before any use beyond regtest.

## Tests

`test/functional/feature_extkey_leaf.py`: non-standard before activation; secp256k1 in
`OP_CHECKSIG` and 2-of-2 `OP_CHECKMULTISIG`; a version-0x00 signature does not verify in a 0x01
leaf; 0x00 leaves unchanged; reserved key type (policy refuses, consensus accepts a non-empty
signature, an empty one fails); validation weight limit. P-521: an unpadded single-key spend
fails the validation weight, a padded one is accepted; hybrid
`<secp256k1> OP_CHECKSIGVERIFY <P-521> OP_CHECKSIG`; mixed 2-of-2 `OP_CHECKMULTISIG`; wrong
message, high S, unprefixed script code and a key off the curve refused by consensus; P-521
validation weight per check against the witness size; a P-521 key in a 0x00 leaf is an invalid
key as before. The test framework has a pure-Python signer (`test_framework/p521.py`).

`src/test/p521_tests.cpp` checks every verdict with both builds of the verifier (64- and
32-bit limbs) and, where it says so, against libecc:
- Wycheproof `ecdsa_secp521r1_sha512_p1363` (318 vectors) and NIST CAVP 186-4 SigVer
  `[P-521,SHA-512]` (15), converted to the key format above by
  `contrib/testgen/gen_p521_test_vectors.py` (`src/test/data/p521_ecdsa_sha512.json`);
  expected result = the source's verdict and low S; against libecc;
- 64 constructed vectors (`contrib/testgen/gen_p521_constructed_vectors.py`,
  `src/test/data/p521_constructed.json`) for corners random signatures never reach: x(R) ≥ n
  (r = x(R) − n), R at infinity, a final doubling (u1·G = u2·Q), r = 1 and r = n − 2,
  u1 = u2 = 1 and u2 = n − 1, s = 1 and s at the low-S boundary, keys ±G, 2G, 3G, plus random
  keys and messages; against libecc;
- about 1 000 damaged valid signatures, keys and messages (a sample against libecc);
- the verifier's self-test of its internals: the generator table, exceptional additions,
  double-scalar multiplication identities, scalar inverses, decompression;
- key/signature edge cases and the interpreter's handling of the key type.

`src/test/fuzz/p521.cpp` (`p521_verify`): both builds against libecc on arbitrary input.

## Benchmark

`bench/p521.cpp`: `P521Verify` (what the node runs), `P521VerifyFe32` (the 32-bit build),
`P521VerifyLibecc` (the reference), `Secp256k1ECDSAVerify`. On the freicoin.ru server
(2 shared vCPU, gcc 13, `-O2`, the site's nodes running beside it), 2026-12-06:

| Benchmark | Time per verification | × secp256k1 |
|---|---|---|
| `Secp256k1ECDSAVerify` (libsecp256k1) | 55.5 µs | 1 |
| `P521Verify` (64-bit limbs, what the node runs) | 477 µs | 8.6 |
| `P521VerifyFe32` (32-bit limbs) | 1.12 ms | 20 |
| `P521VerifyLibecc` (reference) | 35.5 ms | 640 |
| `VerifyScriptBench` (whole P2WPKH input, for scale) | 52.7 µs | — |

With weight 450 the worst case per witness byte is the same as for secp256k1: a block's
4 MWU of witness buys at most ~8 900 P-521 checks, about 4.2 s of verification on one core,
against ~4.4 s for 80 000 secp256k1 checks at weight 50.

The weight 450 follows from this ratio (50 × 8.6 ≈ 430, rounded up). The first prototype verified with libecc alone:
36 ms per check, about 620 × secp256k1, because libecc multiplies in constant time (blinded
Montgomery ladder, complete formulas, generic Montgomery field arithmetic), which is right for
signing secrets and unnecessary for verification.

Room left, if ever needed: a signature cache (a check in the mempool is not repeated in the
block), precomputed tables for Q when keys repeat, a hand-tuned field. Bitcoin's P-521
implementation, once it exists, should be benchmarked the same way before choosing it.
