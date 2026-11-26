#!/usr/bin/env python3
# Copyright (c) 2026 The Freicoin Developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Share chain end to end: shares mined through the stratum server on two nodes are relayed,
both nodes converge on one share chain, coinbases pay every contributor, a late node syncs the
whole chain with getshrchain, and the chain survives a restart (sharechain.dat)."""

import hashlib
import json
import select
import socket
import struct
import time

from test_framework.address import key_to_p2wpk
from test_framework.key import ECKey
from test_framework.test_framework import FreicoinTestFramework
from test_framework.wallet_util import bytes_to_wif
from test_framework.util import (
    p2p_port,
    assert_equal,
    assert_greater_than_or_equal,
    stratum_port,
)

# regtest share target: compact 0x207fffff
SHARE_TARGET = 0x7fffff << (8 * (0x20 - 3))
SHARE_COMMIT_ID = "4b4a4948"


def dsha(b):
    return hashlib.sha256(hashlib.sha256(b).digest()).digest()


def swap32(h):
    b = bytes.fromhex(h)
    return b"".join(b[i:i + 4][::-1] for i in range(0, len(b), 4))


class StratumMiner:
    """Just enough stratum v1 to take one work unit, find a hash under the share target and
    submit it. Lines are read with select() on the raw socket (a timed-out makefile() object
    cannot be read again). Message dispatch looks at `method` first: the server reuses small
    ids."""

    def __init__(self, port, address, log):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=60)
        self.sock.setblocking(True)
        self.buf = b""
        self.log = log
        self.address = address
        self.extranonce1 = None
        self.en2size = 4
        self.send({"id": 1, "method": "mining.subscribe", "params": ["feature_sharechain/0.1"]})
        self.send({"id": 2, "method": "mining.authorize", "params": [address + "+0.000001", "x"]})

    def send(self, m):
        self.sock.sendall((json.dumps(m) + "\n").encode())

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass

    def readline(self, timeout=60):
        """One JSON line, or None when nothing arrives within `timeout` seconds."""
        deadline = time.time() + timeout
        while b"\n" not in self.buf:
            remaining = deadline - time.time()
            if remaining <= 0:
                return None
            ready, _, _ = select.select([self.sock], [], [], remaining)
            if not ready:
                return None
            chunk = self.sock.recv(65536)
            if not chunk:
                raise AssertionError("stratum connection closed")
            self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        return json.loads(line)

    def mine_one(self):
        """Wait for work, solve it, submit, and return the submit result."""
        while True:
            m = self.readline()
            if m is None:
                raise AssertionError("no stratum work within 60 s")
            if m.get("method") == "mining.notify":
                if self.extranonce1 is None:
                    continue
                # work may have been superseded while we were idle (new block or share chain
                # tip): drain queued notifications and mine the newest
                job = m["params"]
                while True:
                    extra = self.readline(timeout=0.5)
                    if extra is None:
                        break
                    if extra.get("method") == "mining.notify":
                        job = extra["params"]
                return self.solve_and_submit(job)
            if m.get("method") == "mining.set_difficulty":
                continue
            if m.get("id") == 1 and m.get("result"):
                self.extranonce1 = m["result"][1]
                self.en2size = m["result"][2]

    def solve_and_submit(self, job):
        job_id, prevhash, coinb1, coinb2, merkle, version, nbits, ntime = job[:8]
        en2hex = "00" * self.en2size
        coinbase = bytes.fromhex(coinb1 + self.extranonce1 + en2hex + coinb2)
        root = dsha(coinbase)
        for br in merkle:
            root = dsha(root + bytes.fromhex(br))
        hdr = struct.pack("<I", int(version, 16)) + swap32(prevhash) + root + struct.pack("<I", int(ntime, 16)) + struct.pack("<I", int(nbits, 16))
        for nonce in range(0, 1 << 20):
            h = dsha(hdr + struct.pack("<I", nonce))
            if int.from_bytes(h, "little") <= SHARE_TARGET:
                self.send({"id": 100, "method": "mining.submit", "params": [self.address + "+0.000001", job_id, en2hex, ntime, "%08x" % nonce]})
                # the reply may be preceded by new work; keep reading until the id-100 reply
                while True:
                    r = self.readline()
                    if r is None:
                        raise AssertionError("no reply to mining.submit within 60 s")
                    if r.get("id") == 100:
                        return r.get("result"), r.get("error")
        raise AssertionError("no share found in 2^20 nonces")


def stratum_authorize(port, username):
    """Subscribe and authorize as `username`; returns the authorize reply's (result, error)."""
    sock = socket.create_connection(("127.0.0.1", port), timeout=30)
    try:
        sock.sendall((json.dumps({"id": 1, "method": "mining.subscribe", "params": ["feature_sharechain/0.1"]}) + "\n").encode())
        sock.sendall((json.dumps({"id": 2, "method": "mining.authorize", "params": [username, "x"]}) + "\n").encode())
        buf = b""
        deadline = time.time() + 30
        while time.time() < deadline:
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                m = json.loads(line)
                # the server reuses small ids for its own notifications: skip anything with a method
                if m.get("id") == 2 and "method" not in m:
                    return m.get("result"), m.get("error")
            ready, _, _ = select.select([sock], [], [], max(0, deadline - time.time()))
            if not ready:
                break
            chunk = sock.recv(65536)
            if not chunk:
                break
            buf += chunk
        raise AssertionError("no mining.authorize reply")
    finally:
        sock.close()

class ShareChainTest(FreicoinTestFramework):
    def add_options(self, parser):
        self.add_wallet_options(parser, legacy=False)

    def set_test_params(self):
        self.num_nodes = 3
        self.setup_clean_chain = True
        self.extra_args = [self.node_args(i) for i in range(3)]

    def node_args(self, i):
        return [
            "-stratum=1",
            "-stratumbind=127.0.0.1",
            "-stratumport=%d" % stratum_port(i),
            "-stratumallowip=127.0.0.1",
            "-sharechain=regtest",
            "-miningmindiff=0.000001",
            "-debug=stratum",
        ]

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()

    def setup_network(self):
        self.setup_nodes()
        # node2 stays isolated until the sync test
        self.connect_nodes(0, 1)

    def sc(self, node):
        return node.getsharechaininfo()

    def state(self, node):
        i = self.sc(node)
        return (i["height"], i["tip"], i["chainshares"], i["fruits"])

    def wait_same_tip(self, a, b, timeout=60):
        """Both nodes know the same shares and agree on the chain tip (which may still be empty
        while only fruits exist: one share in chainfactor is a chain share)."""
        self.wait_until(lambda: self.state(a) == self.state(b), timeout=timeout)

    def run_test(self):
        n0, n1, n2 = self.nodes
        self.log.info("bootstrap: 110 blocks on node0, node1 follows")
        self.generate(n0, 110, sync_fun=lambda: self.sync_blocks([n0, n1]))
        addr = [n.getnewaddress("", "bech32") for n in self.nodes]

        info = self.sc(n0)
        assert_equal(info["enabled"], True)
        assert_equal(info["network"], "regtest")
        assert_equal(info["sharebits"], "207fffff")
        assert_equal(info["height"], -1)

        self.log.info("mine shares alternately on node0 and node1; each must reach the other")
        miners = [StratumMiner(stratum_port(i), addr[i], self.log) for i in (0, 1)]
        rounds = 6
        mined = 0
        for r in range(rounds):
            for i in (0, 1):
                result, error = miners[i].mine_one()
                assert_equal(error, None)
                mined += 1
                self.wait_until(lambda: self.sc(self.nodes[i])["fruits"] >= mined, timeout=30)
                self.wait_same_tip(n0, n1)
        # One share in chainfactor (4) is a chain share, so 12 shares leave a ~3% chance of
        # none at all: keep mining (alternately) until the chain has started.
        extra = 0
        # Keep going until the window credits both miners: a chain share found early lists
        # only the fruits before it, which may all be one miner's.  Then one more share
        # (every regtest share is a block) pays from that window.
        credited = lambda: {c["address"] for c in n0.getsharecredits()["credits"]}
        while (self.sc(n0)["chainshares"] < 1 or not {addr[0], addr[1]} <= credited()) and extra < 80:
            i = extra % 2
            result, error = miners[i].mine_one()
            assert_equal(error, None)
            mined += 1
            extra += 1
            self.wait_until(lambda: self.sc(self.nodes[i])["fruits"] >= mined, timeout=30)
            self.wait_same_tip(n0, n1)
        i = extra % 2
        assert_equal(miners[i].mine_one()[1], None)
        mined += 1
        self.wait_until(lambda: self.sc(self.nodes[i])["fruits"] >= mined, timeout=30)
        self.wait_same_tip(n0, n1)
        for m in miners:
            m.close()

        a, b = self.sc(n0), self.sc(n1)
        assert_equal(self.state(n0), self.state(n1))
        assert_greater_than_or_equal(a["fruits"], 2 * rounds)
        assert_greater_than_or_equal(a["chainshares"], 1)
        assert a["tip"] != ""
        self.log.info("share chain on both nodes: height %d, %d chain shares, %d fruits", a["height"], a["chainshares"], a["fruits"])

        self.log.info("every regtest share is also a block: the tip coinbase pays both miners and ends with the share commitment")
        self.sync_blocks([n0, n1])
        tip = n0.getblock(n0.getbestblockhash(), 2)
        vout = tip["tx"][0]["vout"]
        payees = {o["scriptPubKey"].get("address") for o in vout if o["scriptPubKey"].get("address")}
        assert addr[0] in payees and addr[1] in payees, payees
        commit = vout[-1]["scriptPubKey"]["hex"]
        assert commit.startswith("6a24") and commit.endswith(SHARE_COMMIT_ID), commit
        assert_equal(vout[-1]["value"], 0)

        self.log.info("node2 joins late and syncs the whole share chain with getshrchain")
        self.connect_nodes(2, 0)
        self.sync_blocks()
        self.wait_same_tip(n0, n2, timeout=90)
        c = self.sc(n2)
        assert_equal(c["chainshares"], a["chainshares"])
        assert_equal(c["fruits"], a["fruits"])

        self.log.info("node0 restarts and reloads its share chain from sharechain.dat")
        before = self.sc(n0)
        self.restart_node(0, extra_args=self.node_args(0))
        after = self.sc(n0)
        assert_equal(after["tip"], before["tip"])
        assert_equal(after["chainshares"], before["chainshares"])
        assert_equal(after["fruits"], before["fruits"])
        self.connect_nodes(0, 1)

        self.log.info("a share mined after the restart still propagates")
        m = StratumMiner(stratum_port(0), addr[0], self.log)
        result, error = m.mine_one()
        m.close()
        assert_equal(error, None)
        self.wait_until(lambda: self.sc(n0)["fruits"] > before["fruits"], timeout=30)
        self.wait_same_tip(n0, n1)

        self.log.info("a transfer moves a miner's credits to another address from the next chain share on")
        key = ECKey()
        key.generate(compressed=True)
        pub = key.get_pubkey().get_bytes()
        seller = key_to_p2wpk(pub)
        wif = bytes_to_wif(key.get_bytes())
        m = StratumMiner(stratum_port(0), seller, self.log)
        for _ in range(3):
            result, error = m.mine_one()
            assert_equal(error, None)
        m.close()
        owners = lambda node: {c["address"]: c["fruits"] for c in node.getsharecredits()["credits"]}
        # credited once a chain share lists them: mine on node1 until then
        m = StratumMiner(stratum_port(1), addr[1], self.log)
        while owners(n0).get(seller, 0) < 3:
            result, error = m.mine_one()
            assert_equal(error, None)
            self.wait_same_tip(n0, n1)
        sold = owners(n0)[seller]
        txid = n0.transfershares(wif, addr[2])
        assert_equal(n0.listsharetxs()["pool"][0]["txid"], txid)
        self.wait_until(lambda: len(n1.listsharetxs()["pool"]) == 1, timeout=30)
        # the next chain share (mined on node1, which holds the tx) applies it
        while seller in owners(n0):
            result, error = m.mine_one()
            assert_equal(error, None)
            self.wait_same_tip(n0, n1)
        assert_equal(n0.listsharetxs()["pool"], [])
        assert_greater_than_or_equal(owners(n0)[addr[2]], sold)
        assert_equal(owners(n0), owners(n1))
        # and the next block pays the buyer, not the seller
        result, error = m.mine_one()
        assert_equal(error, None)
        m.close()
        self.sync_blocks([n0, n1])
        tip = n1.getblock(n1.getbestblockhash(), 2)
        payees = {o["scriptPubKey"].get("address") for o in tip["tx"][0]["vout"] if o["scriptPubKey"].get("address")}
        assert addr[2] in payees and seller not in payees, payees

        self.log.info("a storefront flow: the node never sees the key (createsharetransfer, sign outside, completesharetx, sendsharetx)")
        key2 = ECKey()
        key2.generate(compressed=True)
        pub2 = key2.get_pubkey().get_bytes()
        seller2 = key_to_p2wpk(pub2)
        m = StratumMiner(stratum_port(0), seller2, self.log)
        for _ in range(2):
            result, error = m.mine_one()
            assert_equal(error, None)
        m.close()
        m = StratumMiner(stratum_port(1), addr[1], self.log)
        while owners(n0).get(seller2, 0) < 2:
            result, error = m.mine_one()
            assert_equal(error, None)
            self.wait_same_tip(n0, n1)
        unsigned = n0.createsharetransfer(pub2.hex(), addr[1])
        assert_equal(unsigned["from"], seller2)
        assert_equal(n0.decodesharetx(unsigned["hex"])["signed"], False)
        sig = key2.sign_ecdsa(bytes.fromhex(unsigned["sighash"]))
        signed = n0.completesharetx(unsigned["hex"], sig.hex())
        assert_equal(n0.decodesharetx(signed["hex"])["txid"], signed["txid"])
        assert_equal(n0.sendsharetx(signed["hex"]), signed["txid"])
        assert_equal(n0.listsharetxs()["pool"][0]["txid"], signed["txid"])
        while seller2 in owners(n0):
            result, error = m.mine_one()
            assert_equal(error, None)
            self.wait_same_tip(n0, n1)
        m.close()
        assert_equal(owners(n0), owners(n1))

        self.log.info("a quiet chain still keeps a stratum connection alive: the work is sent again")
        # cgminer-based miners drop a connection silent for ~90 s; with no block and no share
        # the server must still speak within KEEPALIVE_SECONDS (30) plus its 15 s wake-up
        m = StratumMiner(stratum_port(0), addr[0], self.log)
        height = n0.getblockcount()
        notes = []
        deadline = time.time() + 60
        while time.time() < deadline and not (notes and notes[-1] - notes[0] >= 20):
            msg = m.readline(timeout=max(0.1, deadline - time.time()))
            if msg is not None and msg.get("method") == "mining.notify":
                notes.append(time.time())
        assert_equal(n0.getblockcount(), height)
        # the work sent on connecting, and again later with nothing new in between
        assert notes and notes[-1] - notes[0] >= 20, notes
        m.close()

        self.log.info("stratum usernames: address.worker is accepted; a non-address only with -stratumanyusername")
        assert_equal(stratum_authorize(stratum_port(0), addr[0] + ".rig1"), (True, None))
        assert_equal(stratum_authorize(stratum_port(0), addr[0] + ".rig1+0.000001"), (True, None))
        result, error = stratum_authorize(stratum_port(0), "x")
        assert error is not None and "Invalid Freicoin address" in error["message"], error
        # a default address alone does not take placeholder usernames (a public stratum)
        self.restart_node(2, extra_args=self.node_args(2) + ["-defaultminingaddress=" + addr[2]])
        result, error = stratum_authorize(stratum_port(2), "x")
        assert error is not None and "Invalid Freicoin address" in error["message"], error
        self.restart_node(2, extra_args=self.node_args(2) + ["-defaultminingaddress=" + addr[2], "-stratumanyusername"])
        assert_equal(stratum_authorize(stratum_port(2), "x"), (True, None))
        assert_equal(stratum_authorize(stratum_port(2), addr[0] + ".rig1"), (True, None))

        self.log.info("a relay-only node (-sharechain, no stratum) signals NODE_SHARECHAIN; a plain node runs no share chain")
        NODE_SHARECHAIN = 1 << 12
        self.restart_node(2, extra_args=["-sharechain=regtest"])
        assert int(n2.getnetworkinfo()["localservices"], 16) & NODE_SHARECHAIN
        assert_equal(self.sc(n2)["enabled"], True)
        self.connect_nodes(2, 0)
        self.wait_same_tip(n0, n2, timeout=90)
        self.restart_node(2, extra_args=[])
        assert not int(n2.getnetworkinfo()["localservices"], 16) & NODE_SHARECHAIN
        assert_equal(self.sc(n2)["enabled"], False)

        self.log.info("an added node that is this node is dropped after the first self-connection")
        self_addr = "127.0.0.1:%d" % p2p_port(2)
        self.restart_node(2, extra_args=["-addnode=" + self_addr])
        self.wait_until(lambda: n2.getaddednodeinfo() == [], timeout=120)

        self.log.info("a share chain that ended below every peer's base (a node off for days, or an old sharechain.dat after a power cut) starts again from a peer's base")
        self.restart_node(2, extra_args=["-sharechain=regtest"])
        self.connect_nodes(2, 0)
        self.wait_same_tip(n0, n2, timeout=90)
        stale_height = self.sc(n2)["height"]
        self.stop_node(2)
        # the others go on until the chain they keep starts above node2's tip and the
        # block node2's tip builds on is SHARECHAIN_STALE_TIP_BLOCKS (144) deep
        m = StratumMiner(stratum_port(0), addr[0], self.log)
        start_blocks = n0.getblockcount()
        while self.sc(n0)["baseheight"] <= stale_height or n0.getblockcount() < start_blocks + 150:
            assert_equal(m.mine_one()[1], None)
        self.start_node(2, extra_args=["-sharechain=regtest"])
        assert_equal(self.sc(n2)["height"], stale_height)
        self.connect_nodes(2, 0)
        self.sync_blocks([n0, n2])
        # the next share node2 hears of hangs from an anchor it lacks: it asks for the
        # chain, gets the peer's pruned base, and drops its own dead chain for it
        assert_equal(m.mine_one()[1], None)
        m.close()
        self.wait_until(lambda: self.sc(n2)["tip"] == self.sc(n0)["tip"], timeout=90)
        assert self.sc(n2)["baseheight"] > stale_height, (self.sc(n2)["baseheight"], stale_height)


if __name__ == "__main__":
    ShareChainTest(__file__).main()
