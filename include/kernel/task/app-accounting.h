/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_APP_ACCOUNTING_H
#define KERNEL_APP_ACCOUNTING_H

#include<kernel/ipc/ipcbus.h>

extern int app_cpu_time_call(ipcbus_kcall*call,void*priv);

#endif
