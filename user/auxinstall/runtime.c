// SPDX-License-Identifier: LGPL-3.0-or-later
#include "runtime.h"

#include "wasm_export.h"

#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <sys/types.h>
#include <unistd.h>

static bool runtime_initialized;
static pid_t runtime_pid;

static void *auxinstall_wasm_malloc(mem_alloc_usage_t usage,
	unsigned int size)
{
	(void)usage;
	return malloc(size);
}

static void *auxinstall_wasm_realloc(mem_alloc_usage_t usage,
	bool full_size_mmaped, void *ptr, unsigned int size)
{
	(void)usage;
	(void)full_size_mmaped;
	return realloc(ptr, size);
}

static void auxinstall_wasm_free(mem_alloc_usage_t usage, void *ptr)
{
	(void)usage;
	free(ptr);
}

int auxinstall_wasm_runtime_init(void)
{
	RuntimeInitArgs init = {0};
	pid_t pid = getpid();

	if (runtime_initialized)
		return runtime_pid == pid ? 0 : ECHILD;
	init.mem_alloc_type = Alloc_With_Allocator;
	init.mem_alloc_option.allocator.malloc_func = auxinstall_wasm_malloc;
	init.mem_alloc_option.allocator.realloc_func = auxinstall_wasm_realloc;
	init.mem_alloc_option.allocator.free_func = auxinstall_wasm_free;
	init.running_mode = Mode_Interp;
	if (!wasm_runtime_full_init(&init))
		return ENOMEM;
	runtime_pid = pid;
	runtime_initialized = true;
	return 0;
}

void auxinstall_wasm_runtime_shutdown(void)
{
	if (!runtime_initialized || runtime_pid != getpid())
		return;
	wasm_runtime_destroy();
	runtime_initialized = false;
	runtime_pid = 0;
}
