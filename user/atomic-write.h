/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_USER_ATOMIC_WRITE_H
#define AUXILIARYOS_USER_ATOMIC_WRITE_H

#include<stdint.h>
#include<stddef.h>

typedef int (*user_atomic_writer)(int fd,void*context);
extern int user_atomic_write_stream(const char*path,user_atomic_writer writer,void*context);
extern int user_atomic_write(const char*path,const void*data,size_t size);
/*
 * Replaces the contents of an open file, for callers with no name to rename to.
 * A failed write puts the old bytes back; a power cut can still leave a mix.
 */
extern int user_replace_contents(int fd,const void*data,size_t size);

#endif
