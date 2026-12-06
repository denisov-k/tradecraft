# fiat-crypto field arithmetic for P-521

Field arithmetic modulo 2^521 - 1 for the P-521 verifier (`src/crypto/p521_impl.h`), generated
by [Fiat Cryptography](https://github.com/mit-plv/fiat-crypto) and proven correct in Coq.

- Source: `fiat-c/src/p521_64.c` and `fiat-c/src/p521_32.c`, tag `v0.1.6`
  (commit 9d0682462646bf645cba7409fa45794dee0418aa), unmodified.
- License: MIT OR Apache-2.0 OR BSD-1-Clause (`COPYRIGHT`, `LICENSE-*`).
- `p521_64.c` (9 limbs of 58/57 bits, needs `unsigned __int128`) is used where the compiler has
  128-bit integers, `p521_32.c` (19 limbs) elsewhere.  Both have the same functions and the
  verifier only uses them through `to_bytes`/`from_bytes`, so it does not depend on the limb
  layout.  The tests run both.
- These `.c` files are not compiled on their own: `src/crypto/p521_fe64.c` and
  `src/crypto/p521_fe32.c` include them.

To update: download the two files from a new tag, replace them, update the tag and commit
here, and run `p521_tests`.
