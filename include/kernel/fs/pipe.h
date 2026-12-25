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

/*
 * Moving data between a pipe and something else, without losing any if the
 * other side takes less or a signal comes. All but the last two may block, on
 * an end without O_NONBLOCK and only if wait is set, and else return EAGAIN.
 */
// copies out up to size bytes and keeps other readers off until pipe_take_end() says how many go
extern int pipe_take_begin(file*fo,void*buffer,size_t size,bool wait,size_t*got);
// waits for room, up to size, which if held stays free of other writers until pipe_put()
extern int pipe_put_begin(file*fo,size_t size,bool wait,bool hold,size_t*room);
extern void pipe_take_end(file*fo,size_t taken);
// writes what there is room for, which is all of it in held room
extern size_t pipe_put(file*fo,const void*buffer,size_t size,bool held);
extern bool pipe_same(file*a,file*b);
#endif

#ifdef __cplusplus
}
#endif
#endif
