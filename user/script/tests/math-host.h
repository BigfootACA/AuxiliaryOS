/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<math.h>
/* Avoid collisions between glibc aliases and musl's internal declarations. */
#define __sin script_math_sin
#define __cos script_math_cos
#define __tan script_math_tan
#define __sinl script_math_sinl
#define __cosl script_math_cosl
#define __tanl script_math_tanl
