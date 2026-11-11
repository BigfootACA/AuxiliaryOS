/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_USER_ATOMIC_WRITE_H
#define AUXILIARYOS_USER_ATOMIC_WRITE_H

#include<stdint.h>
#include<stddef.h>

extern int user_atomic_write(const char*path,const void*data,size_t size);

#endif
