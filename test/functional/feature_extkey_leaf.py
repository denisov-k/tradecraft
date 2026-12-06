#!/usr/bin/env python3
# Copyright (c) 2026 The Freicoin Developers
# Distributed under the conjunctive terms of BOTH version 3 of the GNU
# Affero General Public License as published by the Free Software
# Foundation AND the MIT/X11 software license.  See the file COPYING.
"""Witness v0 extended-key leaves (leaf version 0x01), doc/extkey-leaf.md.

An extended-key leaf runs like a version 0x00 leaf, but its signature checks
dispatch on the first byte of the public key (the key type), spend a
validation weight budget, and sign the script code prefixed with the leaf
version.  Checked here:

- before activation the leaf version is unknown: spends are non-standard;
- secp256k1 keys (0x02/0x03) work in OP_CHECKSIG and OP_CHECKMULTISIG;
- a signature made for a version 0x00 leaf does not verify in a 0x01 leaf;
- a reserved key type passes any non-empty signature by consensus (room for a
  soft fork) but is refused by policy, and fails with an empty signature;
- too many signature checks for the witness size fail the input;
- P-521 keys (0x12/0x13): a single-key spend, a hybrid secp256k1 + P-521
  script, a mixed 2-of-2 OP_CHECKMULTISIG; a wrong message, a high S and an
  invalid key are refused (by consensus, not only policy); P-521 checks spend
  their own validation weight (more than a signature brings, so P-521 spends
  carry padding); in a version 0x00 leaf a P-521 key is just an
  invalid key, as before.
"""

from test_framework.key import ECKey
from test_framework import p521
from test_framework.messages import (
    COutPoint,
    CTransaction,
    CTxIn,
    CTxInWitness,
    CTxOut,
    ser_string_vector,
)
from test_framework.script import (
    CScript,
    OP_0,
    OP_2,
    OP_2DROP,
    OP_2DUP,
    OP_CHECKMULTISIG,
    OP_CHECKSIG,
    OP_CHECKSIGVERIFY,
    OP_NOT,
    SIGHASH_ALL,
    SegwitV0SignatureHash,
    hash256,
)
from test_framework.test_framework import FreicoinTestFramework
from test_framework.util import (
    assert_equal,
    assert_raises_rpc_error,
)
from test_framework.wallet import MiniWallet

ACTIVATION = 200
LEAF_V0 = 0x00
LEAF_EXTKEY = 0x01
RESERVED_KEY = bytes([0x20]) + bytes(range(32))   # an undefined key type
# a P-521 key whose x is not on the curve (x^3 - 3x + b is not a square for x = 3)
P521_OFF_CURVE_KEY = bytes([p521.TAG_EVEN]) + (3).to_bytes(p521.FIELD_BYTES, 'big')
NULLFAIL = "Signature must be zero for failed CHECK(MULTI)SIG operation"
FALSE_TOP = "Script evaluated without error but finished with a false/empty top stack element"
WEIGHT = "Too much signature validation relative to witness weight in an extended-key leaf"
VALIDATION_WEIGHT_OFFSET = 50
P521_WEIGHT = 450  # EXTKEY_VALIDATION_WEIGHT_P521
# The largest standard stack item in a 0x01 leaf (one P-521 signature): padding a P-521 spend
# needs, since a check costs more validation weight than its signature adds to the witness.
PAD = bytes(p521.SIGNATURE_SIZE + 1)


def leaf(version, script):
    return bytes([version]) + bytes(script)


def leaf_spk(version, script):
    # single-leaf tree: the 32-byte program is the hash of the leaf itself
    return CScript([OP_0, hash256(leaf(version, script))])


class ExtKeyLeafTest(FreicoinTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        self.setup_clean_chain = True
        self.extra_args = [["-testactivationheight=extkey@%d" % ACTIVATION, "-acceptnonstdtxn=0"]]

    def fund(self, script, version=LEAF_EXTKEY, amount=1_000_000):
        sent = self.wallet.send_to(from_node=self.node, scriptPubKey=leaf_spk(version, script), amount=amount)
        self.generate(self.node, 1)
        return {"txid": sent["txid"], "vout": sent["sent_vout"], "amount": amount, "refheight": sent["tx"].lock_height}

    def spend_tx(self, utxo):
        tx = CTransaction()
        tx.vin = [CTxIn(COutPoint(int(utxo["txid"], 16), utxo["vout"]))]
        tx.vout = [CTxOut(utxo["amount"] - 10_000, self.wallet.get_scriptPubKey())]
        tx.lock_height = utxo["refheight"]
        tx.wit.vtxinwit = [CTxInWitness()]
        return tx

    def sign(self, key, tx, utxo, script_code):
        sighash = SegwitV0SignatureHash(script_code, tx, 0, SIGHASH_ALL, utxo["amount"], utxo["refheight"])
        return key.sign_ecdsa(sighash) + bytes([SIGHASH_ALL])

    def sign_p521(self, key, tx, utxo, script_code, amount=None, low_s=True):
        # the same signature hash as for secp256k1; P-521 signs SHA-512 of it
        sighash = SegwitV0SignatureHash(script_code, tx, 0, SIGHASH_ALL, utxo["amount"] if amount is None else amount, utxo["refheight"])
        sig = key.sign(sighash, low_s=low_s)
        assert_equal(p521.verify(key.get_pubkey(), sig, sighash), low_s)
        return sig + bytes([SIGHASH_ALL])

    def refused(self, tx_hex, reason):
        """Refused by the mempool (with the given reason) and in a block."""
        assert_raises_rpc_error(-26, reason, self.node.sendrawtransaction, tx_hex)
        assert_raises_rpc_error(-25, "block-validation-failed", self.mine_raw, tx_hex)

    def accepted(self, tx_hex):
        self.node.sendrawtransaction(tx_hex)
        self.generate(self.node, 1)

    def finish(self, tx, stack, version, script):
        # witness: script inputs, then the leaf, then the (empty) Merkle proof
        tx.wit.vtxinwit[0].scriptWitness.stack = stack + [leaf(version, script), b""]
        tx.rehash()
        return tx.serialize().hex()

    def weight_budget(self, tx):
        return VALIDATION_WEIGHT_OFFSET + len(ser_string_vector(tx.wit.vtxinwit[0].scriptWitness.stack))

    def mine_raw(self, tx_hex):
        return self.generateblock(self.node, output=self.wallet.get_address(), transactions=[tx_hex])

    def run_test(self):
        self.node = self.nodes[0]
        self.wallet = MiniWallet(self.node)
        self.generate(self.wallet, 120)

        key = ECKey()
        key.generate()
        pk = key.get_pubkey().get_bytes()
        single = CScript([pk, OP_CHECKSIG])

        self.log.info("before activation a 0x01 leaf is an unknown leaf version: non-standard")
        utxo = self.fund(single)
        tx = self.spend_tx(utxo)
        sig = self.sign(key, tx, utxo, CScript(leaf(LEAF_EXTKEY, single)))
        early = self.finish(tx, [sig], LEAF_EXTKEY, single)
        assert_raises_rpc_error(-26, "Witness version reserved for soft-fork upgrades", self.node.sendrawtransaction, early)
        assert_equal(self.node.getdeploymentinfo()["deployments"]["extkey"]["active"], False)

        self.generate(self.node, ACTIVATION - self.node.getblockcount())
        assert_equal(self.node.getdeploymentinfo()["deployments"]["extkey"]["active"], True)

        self.log.info("secp256k1 key in a 0x01 leaf: the same transaction is now standard and valid")
        self.node.sendrawtransaction(early)
        self.generate(self.node, 1)

        self.log.info("a signature over the unprefixed script code (a version 0x00 leaf) does not verify")
        utxo = self.fund(single)
        tx = self.spend_tx(utxo)
        sig_v0 = self.sign(key, tx, utxo, single)
        assert_raises_rpc_error(-26, "Signature must be zero for failed CHECK(MULTI)SIG operation",
                                self.node.sendrawtransaction, self.finish(tx, [sig_v0], LEAF_EXTKEY, single))
        # ... and the right one does
        sig = self.sign(key, tx, utxo, CScript(leaf(LEAF_EXTKEY, single)))
        self.node.sendrawtransaction(self.finish(tx, [sig], LEAF_EXTKEY, single))
        self.generate(self.node, 1)

        self.log.info("version 0x00 leaves are unchanged")
        utxo = self.fund(single, version=LEAF_V0)
        tx = self.spend_tx(utxo)
        sig = self.sign(key, tx, utxo, single)
        self.node.sendrawtransaction(self.finish(tx, [sig], LEAF_V0, single))
        self.generate(self.node, 1)

        self.log.info("2-of-2 OP_CHECKMULTISIG with secp256k1 keys in a 0x01 leaf")
        key2 = ECKey()
        key2.generate()
        multi = CScript([OP_2, pk, key2.get_pubkey().get_bytes(), OP_2, OP_CHECKMULTISIG])
        utxo = self.fund(multi)
        tx = self.spend_tx(utxo)
        code = CScript(leaf(LEAF_EXTKEY, multi))
        sigs = [self.sign(key, tx, utxo, code), self.sign(key2, tx, utxo, code)]
        # the first element is the MULTISIG_HINT bitfield of skipped keys: none
        self.node.sendrawtransaction(self.finish(tx, [b""] + sigs, LEAF_EXTKEY, multi))
        self.generate(self.node, 1)

        self.log.info("a reserved key type: refused by policy, valid by consensus with a non-empty signature")
        reserved = CScript([RESERVED_KEY, OP_CHECKSIG])
        utxo = self.fund(reserved)
        tx_hex = self.finish(self.spend_tx(utxo), [b"\x01" * 64], LEAF_EXTKEY, reserved)
        assert_raises_rpc_error(-26, "Public key version reserved for soft-fork upgrades", self.node.sendrawtransaction, tx_hex)
        height = self.node.getblockcount()
        self.mine_raw(tx_hex)
        assert_equal(self.node.getblockcount(), height + 1)

        self.log.info("... and an empty signature against it is a failed check")
        utxo = self.fund(reserved)
        tx_hex = self.finish(self.spend_tx(utxo), [b""], LEAF_EXTKEY, reserved)
        # a refused block reports only block-validation-failed (the parallel script checks drop the
        # reason); the contrast with the accepted block above is what shows the rule
        assert_raises_rpc_error(-25, "block-validation-failed", self.mine_raw, tx_hex)

        self.log.info("validation weight: signature checks are limited by the witness size")
        def repeated(checks):
            # sig pk -> (2DUP CHECKSIGVERIFY) x (checks-1), CHECKSIG: `checks` checks of one signature
            return CScript([pk] + [OP_2DUP, OP_CHECKSIGVERIFY] * (checks - 1) + [OP_CHECKSIG])
        for checks, ok in ((2, True), (8, False)):
            script = repeated(checks)
            utxo = self.fund(script)
            tx = self.spend_tx(utxo)
            sig = self.sign(key, tx, utxo, CScript(leaf(LEAF_EXTKEY, script)))
            tx_hex = self.finish(tx, [sig], LEAF_EXTKEY, script)
            if ok:
                self.node.sendrawtransaction(tx_hex)
                self.generate(self.node, 1)
            else:
                assert_raises_rpc_error(-26, "Too much signature validation relative to witness weight in an extended-key leaf",
                                        self.node.sendrawtransaction, tx_hex)
                assert_raises_rpc_error(-25, "block-validation-failed", self.mine_raw, tx_hex)

        self.test_p521(key)

    def test_p521(self, key):
        pk = key.get_pubkey().get_bytes()
        pkey = p521.P521Key.from_seed(b"extkey-leaf p521")
        ppk = pkey.get_pubkey()
        assert_equal(len(ppk), p521.PUBKEY_SIZE)

        # Each P-521 check costs P521_WEIGHT of validation weight, more than the budget a single
        # signature brings: the scripts below drop two PAD items first (OP_2DROP).
        self.log.info("P-521: single key; without padding the witness does not pay for the check")
        plain = CScript([ppk, OP_CHECKSIG])
        utxo = self.fund(plain)
        tx = self.spend_tx(utxo)
        sig = self.sign_p521(pkey, tx, utxo, CScript(leaf(LEAF_EXTKEY, plain)))
        assert_equal(len(sig), p521.SIGNATURE_SIZE + 1)
        tx_hex = self.finish(tx, [sig], LEAF_EXTKEY, plain)
        assert self.weight_budget(tx) < P521_WEIGHT
        self.refused(tx_hex, WEIGHT)

        single = CScript([OP_2DROP, ppk, OP_CHECKSIG])
        code = CScript(leaf(LEAF_EXTKEY, single))
        utxo = self.fund(single)
        tx = self.spend_tx(utxo)
        good = self.finish(tx, [self.sign_p521(pkey, tx, utxo, code), PAD, PAD], LEAF_EXTKEY, single)
        assert self.weight_budget(tx) >= P521_WEIGHT

        self.log.info("P-521: wrong message, high S: refused by consensus")
        self.refused(self.finish(tx, [self.sign_p521(pkey, tx, utxo, code, amount=utxo["amount"] + 1), PAD, PAD], LEAF_EXTKEY, single), NULLFAIL)
        self.refused(self.finish(tx, [self.sign_p521(pkey, tx, utxo, code, low_s=False), PAD, PAD], LEAF_EXTKEY, single), NULLFAIL)
        self.log.info("P-521: a signature over the unprefixed script code does not verify")
        self.refused(self.finish(tx, [self.sign_p521(pkey, tx, utxo, single), PAD, PAD], LEAF_EXTKEY, single), NULLFAIL)
        self.accepted(good)

        self.log.info("P-521: hybrid <secp256k1> OP_CHECKSIGVERIFY <P-521> OP_CHECKSIG")
        hybrid = CScript([OP_2DROP, pk, OP_CHECKSIGVERIFY, ppk, OP_CHECKSIG])
        code = CScript(leaf(LEAF_EXTKEY, hybrid))
        utxo = self.fund(hybrid)
        tx = self.spend_tx(utxo)
        sig_k1 = self.sign(key, tx, utxo, code)
        sig_p = self.sign_p521(pkey, tx, utxo, code)
        # both signatures are needed
        self.refused(self.finish(tx, [b"", sig_k1, PAD, PAD], LEAF_EXTKEY, hybrid), FALSE_TOP)
        self.refused(self.finish(tx, [sig_p, self.sign(key, tx, utxo, hybrid), PAD, PAD], LEAF_EXTKEY, hybrid), NULLFAIL)
        self.accepted(self.finish(tx, [sig_p, sig_k1, PAD, PAD], LEAF_EXTKEY, hybrid))

        self.log.info("P-521: mixed 2-of-2 OP_CHECKMULTISIG (secp256k1 + P-521)")
        multi = CScript([OP_2DROP, OP_2, pk, ppk, OP_2, OP_CHECKMULTISIG])
        code = CScript(leaf(LEAF_EXTKEY, multi))
        utxo = self.fund(multi)
        tx = self.spend_tx(utxo)
        sigs = [self.sign(key, tx, utxo, code), self.sign_p521(pkey, tx, utxo, code)]
        high_s = [sigs[0], self.sign_p521(pkey, tx, utxo, code, low_s=False)]
        # the first element is the MULTISIG_HINT bitfield of skipped keys: none; a hinted
        # signature that fails is refused (consensus in witness scripts)
        self.refused(self.finish(tx, [b""] + high_s + [PAD, PAD], LEAF_EXTKEY, multi), "Failed signature check with non-empty signature argument")
        self.accepted(self.finish(tx, [b""] + sigs + [PAD, PAD], LEAF_EXTKEY, multi))

        self.log.info("P-521: a key not on the curve fails the check (NULLFAIL with a signature, false without)")
        bad = CScript([OP_2DROP, P521_OFF_CURVE_KEY, OP_CHECKSIG])
        utxo = self.fund(bad)
        tx = self.spend_tx(utxo)
        self.refused(self.finish(tx, [self.sign_p521(pkey, tx, utxo, CScript(leaf(LEAF_EXTKEY, bad))), PAD, PAD], LEAF_EXTKEY, bad), NULLFAIL)
        # an empty signature costs no validation weight: no padding needed
        bad_not = CScript([P521_OFF_CURVE_KEY, OP_CHECKSIG, OP_NOT])
        utxo = self.fund(bad_not)
        self.accepted(self.finish(self.spend_tx(utxo), [b""], LEAF_EXTKEY, bad_not))

        self.log.info("P-521: each check spends its own validation weight, paid by the witness size")
        # budget = 50 + witness size; checks x P521_WEIGHT must fit
        for checks, pads, ok in ((1, 2, True), (2, 2, False), (2, 6, True), (3, 6, False)):
            script = CScript([OP_2DROP] * (pads // 2) + [ppk] + [OP_2DUP, OP_CHECKSIGVERIFY] * (checks - 1) + [OP_CHECKSIG])
            utxo = self.fund(script)
            tx = self.spend_tx(utxo)
            stack = [self.sign_p521(pkey, tx, utxo, CScript(leaf(LEAF_EXTKEY, script)))] + [PAD] * pads
            tx_hex = self.finish(tx, stack, LEAF_EXTKEY, script)
            assert_equal(self.weight_budget(tx) >= checks * P521_WEIGHT, ok)
            if ok:
                self.accepted(tx_hex)
            else:
                self.refused(tx_hex, WEIGHT)

        self.log.info("P-521 key in a version 0x00 leaf: an invalid secp256k1 key, as before")
        utxo = self.fund(plain, version=LEAF_V0)
        tx = self.spend_tx(utxo)
        # a P-521 signature is not DER: refused by consensus (DERSIG); the mempool already stops at
        # the 80-byte stack item limit, which stays as it was for 0x00 leaves
        self.refused(self.finish(tx, [self.sign_p521(pkey, tx, utxo, plain)], LEAF_V0, plain), "bad-witness-nonstandard")
        # with an empty signature the check is false: a non-standard key, but valid by consensus
        v0_not = CScript([ppk, OP_CHECKSIG, OP_NOT])
        utxo = self.fund(v0_not, version=LEAF_V0)
        tx_hex = self.finish(self.spend_tx(utxo), [b""], LEAF_V0, v0_not)
        assert_raises_rpc_error(-26, "Public key is neither compressed or uncompressed", self.node.sendrawtransaction, tx_hex)
        height = self.node.getblockcount()
        self.mine_raw(tx_hex)
        assert_equal(self.node.getblockcount(), height + 1)


if __name__ == '__main__':
    ExtKeyLeafTest(__file__).main()
