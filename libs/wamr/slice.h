/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUX_WAMR_SLICE_H
#define AUX_WAMR_SLICE_H
#include<stddef.h>
#include<stdint.h>
#define WAMR_MODULE_LIMIT (16U*1024*1024)
#define WAMR_MEMORY_LIMIT (32U*1024*1024)
#define WAMR_HEAP_LIMIT (64U*1024*1024)
#define WAMR_STACK_LIMIT (256U*1024)
#define WAMR_FUEL_LIMIT 1000000
#define WAMR_ERROR_SIZE 256
struct wamr_slice;
/* One owner on one thread per process; input is copied and may then be freed. */
struct wamr_slice*wamr_slice_load(const void*data,size_t len,char*error);
int wamr_slice_run(struct wamr_slice*slice,char*error);
void wamr_slice_free(struct wamr_slice*slice);
#endif
