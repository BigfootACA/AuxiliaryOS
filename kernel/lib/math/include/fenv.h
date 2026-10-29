/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef SCRIPT_FENV_H
#define SCRIPT_FENV_H
#define FE_TONEAREST 0
#define FE_UPWARD 0x400000
#define FE_DOWNWARD 0x800000
#define FE_TOWARDZERO 0xc00000
extern int fesetround(int);
#endif
