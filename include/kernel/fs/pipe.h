/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Pipes
 *
 */

#ifndef _KERNEL_PIPE_H
#define _KERNEL_PIPE_H
#ifdef __cplusplus
extern "C"{
#endif

// the largest write a pipe carries without interleaving
#define PIPE_BUF_SIZE 4096U

// kernel/fs/pipe/pipe.c: register the anonymous pipe filesystem, once, at boot
extern void pipe_init(void);

#if defined(HAVE_file)
/*
 * kernel/fs/pipe/pipe.c: create a pipe and hand back its two ends. Both
 * carry one reference for the caller to install or release. `extra` is
 * ORed into both handles, which is how pipe2 passes O_NONBLOCK on.
 */
extern int pipe_create(file**read_end,file**write_end,file_flag extra);
/* Larger buffers keep the same atomic-write limit as ordinary pipes. */
extern int pipe_create_sized(file**read_end,file**write_end,file_flag extra,size_t capacity);
#endif

#ifdef __cplusplus
}
#endif
#endif
