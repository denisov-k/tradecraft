# libecc (vendored subset)

ANSSI libecc, <https://github.com/libecc/libecc>, tag `v0.9.7`
(commit `73fa4402b15848c700ecbfac2e6e3ed2cee5e362`). Dual BSD/GPLv2 licensed;
Freicoin uses it under the **BSD** license (`LICENSE`).

Used only around P-521 ECDSA verification in extended-key leaves
(`doc/extkey-leaf.md`, key types `0x12`/`0x13`): consensus uses its SHA-512;
its ECDSA verification (`freicoin_p521_verify_libecc` in `src/crypto/p521.c`)
is the independent reference the tests, the fuzz target and the benchmark
compare our verifier with (`src/crypto/p521_impl.h`, about 70x faster). The
rest of the code calls one function, `freicoin_p521_verify()` in
`src/crypto/p521.h`.

## What is here

Unmodified files from upstream:

- `include/` — all public headers (meson.build files removed);
- `src/nn`, `src/fp`, `src/curves` — complete;
- `src/sig`: `ec_key.c`, `ecdsa.c`, `ecdsa_common.c`, `sig_algs.c`;
- `src/hash`: `hash_algs.c`, `sha512.c`, `sha512_core.c`;
- `src/utils`: `utils.c`.

Left out: other signature schemes, other hashes, ECDH, printing helpers,
`external_deps/` (random source, printf, timer), tests, examples, Wycheproof
data and the upstream build files.

`get_random()` and `get_unsafe_random()` are provided by `src/crypto/p521.c`
instead of upstream's `/dev/urandom` reader and `utils/utils_rand.c` (whose
global state would be a data race between script verification threads): verification handles public data only, and a random
source that can fail must not make a valid signature invalid in consensus
code. The replacement is deterministic and cannot fail, which makes this
build of the library unfit for signing.

## Build configuration

`src/Makefile.libecc.include`: `WITH_LIBECC_CONFIG_OVERRIDE` with
`WITH_CURVE_SECP521R1`, `WITH_HASH_SHA512` and `WITH_SIG_ECDSA` (plus
`WITH_STDLIB`), so nothing else is compiled in. The override also sets the size
of the big-number types: every translation unit that includes libecc headers
must see the same defines, which is why only `libecc.la` includes them.

## Updating

Copy the same file set from a new upstream tag, keep `external_deps/` and
`utils/utils_rand.c` out of the vendored tree, update the tag and commit above, and run `p521_tests`.
