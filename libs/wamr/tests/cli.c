// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../../../../user/script/wasm.c"
const script_engine script_js = { .name = "js" };
const script_engine script_lua = { .name = "lua" };
const script_engine script_python = { .name = "py" };
void mp_stack_set_top(void *p) { (void)p; }
int script_loop(script *s, const script_engine *e) { (void)s; (void)e; return 0; }
void script_shutdown(script *s) { (void)s; }
#include "../../../../user/script/main.c"
