/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Type-only shim: host tests never invoke the shared system backend. */
#ifndef WAMR_HOST_IPCBUS_H
#define WAMR_HOST_IPCBUS_H
#include<stdint.h>
#include<stdbool.h>
typedef struct ipcbus_value ipcbus_value;
typedef struct { int unused; } ipcbus_shm_ref;
typedef struct { int unused; } ipcbus_view;
#endif
