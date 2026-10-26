/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _ALLOCA_H
#define _ALLOCA_H
#include<stddef.h>
#define alloca(size) __builtin_alloca(size)
#endif
