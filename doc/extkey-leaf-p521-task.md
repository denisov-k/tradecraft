# Task: P-521 key type for extended-key leaves

Branch: `extkey-leaf` (denisov-k/tradecraft, based on 28.1). Read `doc/extkey-leaf.md` first: the
scaffold is in place (leaf version `0x01`, key-type dispatch, validation weight budget,
regtest-only `extkey` deployment, `test/functional/feature_extkey_leaf.py`). What is missing is the
first new key type. This is a regtest prototype; nothing here is proposed for mainnet, and the
format should be re-checked against Bitcoin's P-521 proposal once it is public.

## What to add

**Key type `0x12` / `0x13`: P-521 (secp521r1) ECDSA.**

| Item | Rule |
|---|---|
| Public key | 67 bytes: tag `0x12` (y even) or `0x13` (y odd), then the 66-byte big-endian x coordinate (SEC1 compressed form with our own tag bytes) |
| Key validity | x < p and x on the curve; otherwise the check fails (empty signature: plain false; non-empty: script failure under NULLFAIL) |
| Signature | 132 bytes `r ‖ s`, each 66 bytes big-endian (IEEE P1363 form), followed by the usual one sighash-type byte |
| Range | 1 ≤ r, s < n |
| Malleability | low S only: s ≤ ⌊n/2⌋ (consensus, not just policy) |
| Message | the 32-byte witness v0 signature hash with the `0x01`-prefixed script code (as for secp256k1 in these leaves), hashed with SHA-512 as FIPS 186 pairs it with P-521 |
| Sighash types | as today, checked with the same STRICTENC rules |
| Validation weight | placeholder 100 per executed non-empty check (a P-521 signature adds 133 bytes of witness); calibrate after benchmarking |

Where it plugs in:

- `EvalChecksigExtKey` in `src/script/interpreter.cpp`: a new `case` for the two tags, above the
  reserved-type `default`; `ExtKeyValidationWeight` gets its cost.
- A new virtual `BaseSignatureChecker::CheckP521Signature(sig, pubkey, scriptCode, sigversion)`
  (default false), implemented in `GenericTransactionSignatureChecker` (computes the sighash like
  `CheckECDSASignature`, then verifies) and forwarded in `DeferringSignatureChecker`. Do not route
  P-521 through `CheckECDSASignature`: that path is shared with version 0x00 and legacy scripts,
  and must not change.
- Signature cache: optional for the prototype.

**Library.** No OpenSSL in consensus (Bitcoin Core removed it). Candidate: ANSSI libecc
(BSD/GPLv2 dual license; use BSD), vendored under `src/`, built with a minimal configuration
(only secp521r1, SHA-512, ECDSA) so nothing else is compiled in. Only verification is needed in
the node. Keep the library behind one small function so it can be swapped for Bitcoin's
implementation later. Note that a configuration-override build changes the size of the library's
big-number types, so every unit that includes its headers must see the same defines.

## Tests

- Unit test: known-answer vectors for P-521 ECDSA-SHA512 (Wycheproof `ecdsa_secp521r1_sha512`,
  NIST CAVP), converted to our compressed-key form; expected result = vector result AND low S.
  Also: bad tag, x ≥ p, x not on the curve, wrong length, high S.
- `feature_extkey_leaf.py`: a test-framework P-521 signer (pure Python is fine), then
  - single P-521 key spend;
  - hybrid `<secp256k1> OP_CHECKSIGVERIFY <P-521> OP_CHECKSIG`;
  - mixed 2-of-2 `OP_CHECKMULTISIG` (secp256k1 + P-521);
  - wrong message, high S, bad key: refused;
  - the same keys in a version 0x00 leaf: unchanged behaviour (P-521 key there is just an
    invalid key).
- Run with `transaction_tests:script_tests` and the new unit test.

## Done when

All of the above pass on regtest, `doc/extkey-leaf.md` lists `0x12/0x13` as defined, and a short
benchmark gives a P-521 verification time to set the validation weight.
