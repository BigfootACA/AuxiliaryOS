/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_WASM_H
#define AUXINSTALL_WASM_H

#include <stddef.h>

struct auxinstall_service;

enum auxinstall_wasm_error {
	AUXINSTALL_WASM_ERROR_RUNTIME = 0x1001,
	AUXINSTALL_WASM_ERROR_LOAD = 0x1002,
	AUXINSTALL_WASM_ERROR_MEMORY = 0x1003,
	AUXINSTALL_WASM_ERROR_INSTANTIATE = 0x1004,
	AUXINSTALL_WASM_ERROR_ENTRY = 0x1005,
	AUXINSTALL_WASM_ERROR_ACTION = 0x1006,
	AUXINSTALL_WASM_ERROR_TRAP = 0x1007,
};

#define AUXINSTALL_WASM_ERROR_LAST AUXINSTALL_WASM_ERROR_TRAP

int auxinstall_run_wasm(struct auxinstall_service *service, const void *data,
	size_t size, char *error, size_t error_size);

#endif
