/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_TESTS_HOST_IPCBUS_H
#define AUXILIARYOS_TESTS_HOST_IPCBUS_H

typedef struct ipcbus_message ipcbus_message;
typedef void(*ipcbus_event_cb)(int,int,const ipcbus_message*,void*);

#endif
