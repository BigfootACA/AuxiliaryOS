// SPDX-License-Identifier: LGPL-3.0-or-later
#include <assert.h>
#include "../../../../user/script/wasm.c"
const script_engine script_js = { .name = "js" };
const script_engine script_lua = { .name = "lua" };
const script_engine script_python = { .name = "py" };
void mp_stack_set_top(void *p) { (void)p; }
int script_loop(script *s, const script_engine *e) { (void)s; (void)e; return 0; }
void script_shutdown(script *s) { (void)s; }
#define main script_main
#include "../../../../user/script/main.c"
#undef main

static void eval_cleanup(const char *dir)
{
	char path[4096];
	script s = { .bus = -1 };
	FILE *f;
	char *data;
	size_t len;

	assert(!wasm_init(&s));
	snprintf(path, sizeof(path), "%s/loop.wasm", dir);
	f = fopen(path, "rb");
	assert(f);
	data = read_source(f, &len);
	assert(data);
	fclose(f);
	assert(wasm_eval(&s, data, len, path, false) < 0);
	assert(s.engine == NULL);
	free(data);
	snprintf(path, sizeof(path), "%s/ok.wasm", dir);
	f = fopen(path, "rb");
	assert(f);
	data = read_source(f, &len);
	assert(data);
	fclose(f);
	assert(!wasm_eval(&s, data, len, path, false));
	wasm_destroy(&s);
	assert(s.engine == NULL);
	free(data);
}

int main(int argc, char **argv)
{
	if (argc == 3 && !strcmp(argv[1], "--selftest")) {
		eval_cleanup(argv[2]);
		return 0;
	}
	return script_main(argc, argv);
}
