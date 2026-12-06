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
   | anything else | reserved | — | — |

   Planned, not implemented: `0x12`/`0x13` P-521 ECDSA, a Schnorr-over-P-521 code if Bitcoin goes
   that way, and post-quantum schemes, one code per parameter set.
2. **Reserved key types** pass any non-empty signature (a later soft fork defines them) and are
   refused by policy (`SCRIPT_VERIFY_DISCOURAGE_UPGRADABLE_PUBKEYTYPE`). An empty public key
   fails the script.
3. **Empty signature** is a failed check (false), as today. A failing non-empty signature fails
   the script in `OP_CHECKSIG` (NULLFAIL); `OP_CHECKMULTISIG` keeps its own rules (MULTISIG_HINT,
   NULLFAIL on cleanup).
4. **What is signed.** The usual witness v0 signature hash (amount, refheight, `lock_height`),
   with the script code prefixed by the leaf version byte `0x01`, so a signature for one leaf
   version never verifies in another.
5. **Validation weight.** Like tapscript: each input starts with a budget of
   `50 + serialized size of its witness`, and every executed check with a non-empty signature
   deducts its key type's cost (secp256k1 and reserved types: 50). Going below zero fails the
   input (`SCRIPT_ERR_EXTKEY_VALIDATION_WEIGHT`). Heavier algorithms will get higher costs; their
   large signatures pay for them.

Mixed key types in one script are allowed, so hybrids are ordinary scripts, e.g.
`<secp256k1 key> OP_CHECKSIGVERIFY <post-quantum key> OP_CHECKSIG`, and so are wallets that commit
an extra, unrevealed post-quantum leaf in every address next to the everyday one.

## Policy

Before activation a `0x01` leaf stays non-standard (unknown leaf version). From the block that
activates it, the mempool checks spends with `SCRIPT_VERIFY_EXTKEY_LEAF`.

## Tests

`test/functional/feature_extkey_leaf.py`: non-standard before activation; secp256k1 in
`OP_CHECKSIG` and 2-of-2 `OP_CHECKMULTISIG`; a version-0x00 signature does not verify in a 0x01
leaf; 0x00 leaves unchanged; reserved key type (policy refuses, consensus accepts a non-empty
signature, an empty one fails); validation weight limit.
