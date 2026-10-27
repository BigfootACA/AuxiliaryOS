// SPDX-License-Identifier: LGPL-3.0-or-later
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

static unsigned int attempts, fail_at;
static void *test_malloc(size_t size)
{
	if (++attempts == fail_at)
		return NULL;
	return malloc(size);
}
static void *test_realloc(void *ptr, size_t size)
{
	if (++attempts == fail_at)
		return NULL;
	return realloc(ptr, size);
}
#define malloc test_malloc
#define realloc test_realloc
#include "../slice.c"
#undef malloc
#undef realloc

static unsigned int checks;
static void check(bool ok)
{
	assert(ok);
	checks++;
}

static uint8_t *read_fixture(const char *dir, const char *name, size_t *len)
{
	char path[4096];
	FILE *f;
	long size;
	uint8_t *p;

	snprintf(path, sizeof(path), "%s/%s.wasm", dir, name);
	f = fopen(path, "rb");
	assert(f);
	assert(!fseek(f, 0, SEEK_END));
	size = ftell(f);
	assert(size >= 0);
	rewind(f);
	p = malloc(size ? (size_t)size : 1);
	assert(p);
	assert(fread(p, 1, size, f) == (size_t)size);
	fclose(f);
	*len = size;
	return p;
}

static void run_case(const char *dir, const char *name, int expected, const char *message)
{
	char error[WAMR_ERROR_SIZE];
	size_t len;
	uint8_t *p = read_fixture(dir, name, &len);
	struct wamr_slice *s = wamr_slice_load(p, len, error);
	int rc = -2;

	memset(p, 0xa5, len);
	free(p);
	if (s)
		rc = wamr_slice_run(s, error);
	if (rc != expected || (message && !strstr(error, message)))
		fprintf(stderr, "%s: rc=%d expected=%d error=%s\n", name, rc, expected, error);
	check(rc == expected);
	if (message)
		check(strstr(error, message) != NULL);
	wamr_slice_free(s);
	check(!heap_used && !active);
}

static void run_boundary_case(const char *dir, const char *name,
			      bool preflight_expected, bool load_expected)
{
	char error[WAMR_ERROR_SIZE];
	size_t len;
	uint8_t *p = read_fixture(dir, name, &len);
	struct wamr_slice *s;

	if (preflight(p, len) != preflight_expected)
		fprintf(stderr, "%s: unexpected preflight result\n", name);
	check(preflight(p, len) == preflight_expected);
	s = wamr_slice_load(p, len, error);
	if ((s != NULL) != load_expected)
		fprintf(stderr, "%s: load=%d expected=%d error=%s\n", name,
			s != NULL, load_expected, error);
	check((s != NULL) == load_expected);
	if (s && wamr_slice_run(s, error)) {
		fprintf(stderr, "%s: run failed: %s\n", name, error);
		check(false);
	}
	free(p);
	wamr_slice_free(s);
	check(!heap_used && !active);
}

int main(int argc, char **argv)
{
	static const char * const reject[] = { "missing", "param", "i64", "void", "start", "ctors",
		"post", "initialize", "nul-hook", "import", "large-memory", "shared",
		"memory64", "big-table", "bad-magic", "bad-section", "bad-opcode",
		"duplicate-export", "loop-__wasm_call_ctors", "loop-__post_instantiate",
		"loop-_initialize" };
	char error[WAMR_ERROR_SIZE];
	uint8_t *p;
	size_t len, i;
	struct wamr_slice *s;
	unsigned int allocations, grow_allocations;

	assert(argc == 2);
	run_case(argv[1], "ok", 0, NULL);
	run_boundary_case(argv[1], "padded-leb", true, true);
	run_boundary_case(argv[1], "custom-between", true, true);
	run_boundary_case(argv[1], "empty-imports", true, true);
	run_boundary_case(argv[1], "import", false, false);
	run_boundary_case(argv[1], "hidden-import", false, false);
	run_boundary_case(argv[1], "memory-over-cap", true, true);
	run_boundary_case(argv[1], "section-order", true, false);
	run_boundary_case(argv[1], "duplicate-type", true, false);
	run_boundary_case(argv[1], "duplicate-memory", true, false);
	run_boundary_case(argv[1], "unknown-section", true, false);
	run_boundary_case(argv[1], "bad-opcode", true, false);
	run_boundary_case(argv[1], "invalid-export-kind", true, false);
	run_boundary_case(argv[1], "invalid-export-index", true, false);
	run_boundary_case(argv[1], "truncated-export-kind", false, false);
	run_boundary_case(argv[1], "truncated-export-index", false, false);
	run_boundary_case(argv[1], "memory-max-below-initial", false, false);
	run_boundary_case(argv[1], "large-memory", false, false);
	run_boundary_case(argv[1], "max-memory", true, true);
	run_boundary_case(argv[1], "start", false, false);
	run_boundary_case(argv[1], "loop-__wasm_call_ctors", false, false);
	run_boundary_case(argv[1], "loop-__post_instantiate", false, false);
	run_boundary_case(argv[1], "loop-_initialize", false, false);
	run_boundary_case(argv[1], "padded-hook", false, false);
	run_case(argv[1], "clang-ok", 0, NULL);
	run_case(argv[1], "clang-loop", -1, "instruction limit exceeded");
	run_case(argv[1], "float-round", 0, NULL);
	run_case(argv[1], "nonzero", -1, "returned 7");
	run_case(argv[1], "loop", -1, "instruction limit exceeded");
	run_case(argv[1], "calls", -1, "instruction limit exceeded");
	run_case(argv[1], "indirect", -1, "instruction limit exceeded");
	run_case(argv[1], "recursive", -1, "stack overflow");
	run_case(argv[1], "trap", -1, "unreachable");
	run_case(argv[1], "grow", 0, NULL);
	run_case(argv[1], "max-memory", 0, NULL);
	run_case(argv[1], "oob", -1, "out of bounds");
	run_case(argv[1], "last-byte", 0, NULL);
	run_case(argv[1], "past-end", -1, "out of bounds");
	run_case(argv[1], "overflow-offset", -1, "out of bounds");
	for (i = 0; i < sizeof(reject) / sizeof(*reject); i++)
		run_case(argv[1], reject[i], -2, NULL);
	p = read_fixture(argv[1], "ok", &len);
	for (i = 0; i < len; i++) {
		s = wamr_slice_load(p, i, error);
		check(!s);
		check(!heap_used && !active);
	}
	check(!wamr_slice_load(p, WAMR_MODULE_LIMIT + 1, error));
	attempts = 0;
	s = wamr_slice_load(p, len, error);
	check(s != NULL);
	allocations = attempts;
	check(!wamr_slice_load(p, len, error));
	wamr_slice_free(s);
	check(!heap_used && !active);
	for (fail_at = 1; fail_at <= allocations; fail_at++) {
		attempts = 0;
		s = wamr_slice_load(p, len, error);
		wamr_slice_free(s);
		check(!heap_used && !active);
	}
	fail_at = 0;
	free(p);
	p = read_fixture(argv[1], "grow", &len);
	attempts = 0;
	s = wamr_slice_load(p, len, error);
	check(s != NULL);
	check(wamr_slice_run(s, error) == 0);
	grow_allocations = attempts;
	allocations += grow_allocations;
	wamr_slice_free(s);
	for (fail_at = 1; fail_at <= grow_allocations; fail_at++) {
		attempts = 0;
		s = wamr_slice_load(p, len, error);
		if (s)
			wamr_slice_run(s, error);
		wamr_slice_free(s);
		check(!heap_used && !active);
	}
	fail_at = 0;
	free(p);
	check(!slice_alloc(Alloc_For_Runtime, WAMR_HEAP_LIMIT));
	check(!slice_alloc(Alloc_For_LinearMemory, WAMR_MEMORY_LIMIT + 1));
	check(!heap_used);
	check(!slice_alloc(Alloc_For_Runtime, UINT_MAX));
	{
		void *edge = slice_alloc(Alloc_For_Runtime, 0);
		size_t header = sizeof(union allocation);

		check(edge && heap_used == header);
		edge = slice_realloc(Alloc_For_Runtime, false, edge, 32);
		check(edge && heap_used == header + 32);
		check(!slice_realloc(Alloc_For_Runtime, false, edge, UINT_MAX));
		check(heap_used == header + 32);
		edge = slice_realloc(Alloc_For_Runtime, false, edge, 0);
		check(edge && heap_used == header);
		slice_release(Alloc_For_Runtime, edge);
		check(!heap_used);
	}
	run_case(argv[1], "ok", 0, NULL);
	printf("wasm: %u checks passed; %u allocation fault points\n", checks, allocations);
	return 0;
}
