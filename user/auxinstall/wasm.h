/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_WASM_H
#define AUXINSTALL_WASM_H

#include <stddef.h>

struct auxinstall_service;

int auxinstall_run_wasm(struct auxinstall_service *service, const void *data,
	size_t size, char *error, size_t error_size);

#endif
