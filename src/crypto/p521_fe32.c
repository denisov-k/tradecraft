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
 *  P-521 verifier on fiat-crypto's 32-bit field arithmetic (19 limbs): used
 *  where the compiler has no 128-bit integers, and always built so the tests
 *  can compare it with the 64-bit one.  See p521_impl.h.
 */

#include <crypto/p521_internal.h>

#include "fiat/p521_32.c"

#define P521_FN(name) freicoin_p521_##name##_fe32
#include "p521_impl.h"
