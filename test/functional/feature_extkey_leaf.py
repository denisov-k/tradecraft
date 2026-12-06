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
- too many signature checks for the witness size fail the input.
"""

from test_framework.key import ECKey
from test_framework.messages import (
    COutPoint,
    CTransaction,
    CTxIn,
    CTxInWitness,
    CTxOut,
)
from test_framework.script import (
    CScript,
    OP_0,
    OP_2,
    OP_2DUP,
    OP_CHECKMULTISIG,
    OP_CHECKSIG,
    OP_CHECKSIGVERIFY,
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

    def finish(self, tx, stack, version, script):
        # witness: script inputs, then the leaf, then the (empty) Merkle proof
        tx.wit.vtxinwit[0].scriptWitness.stack = stack + [leaf(version, script), b""]
        tx.rehash()
        return tx.serialize().hex()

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
        # a refused block reports only block-validation-failed over RPC; the reason is in the log
        with self.node.assert_debug_log(["Script evaluated without error but finished with a false/empty top stack element"]):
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
                with self.node.assert_debug_log(["Too much signature validation relative to witness weight in an extended-key leaf"]):
                    assert_raises_rpc_error(-25, "block-validation-failed", self.mine_raw, tx_hex)


if __name__ == '__main__':
    ExtKeyLeafTest(__file__).main()
