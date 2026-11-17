/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define SCRIPT_TEST
#include"../backend.c"
#include"../value.c"
#include"../javascript.c"
#include"../lua.c"
#ifdef CONFIG_SCRIPT_MICROPYTHON
#include"../python.c"
#endif
#ifdef SCRIPT_NATIVE
#include"../c.c"
#endif
#ifdef SCRIPT_WASM
#include"../wasm.c"
#endif
#include"../main.c"
