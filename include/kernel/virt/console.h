/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A console endpoint is the kernel side of one guest console stream: a
 * model reads what the attached clients wrote and writes what the guest
 * printed, while every client holds an ordinary stream file. All buffers
 * are bounded, every wait is interruptible and a stop ends both
 * directions with end of file.
 */
#ifndef KERNEL_VIRT_CONSOLE_H
#define KERNEL_VIRT_CONSOLE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/ipc/ipcbus.h>

typedef struct virt_console virt_console;
struct file;

/* One read or write is bounded by these rings, never by a host stream. */
#define VIRT_CONSOLE_INPUT_SIZE 4096U
#define VIRT_CONSOLE_OUTPUT_SIZE 8192U
#define VIRT_CONSOLE_MAX_ATTACH 16U
#define VIRT_CONSOLE_MAX 16U

extern void virt_console_ref(virt_console*console);
extern void virt_console_put(virt_console*console);
/* A retained endpoint by id, or NULL once it has ended. */
extern virt_console*virt_console_lookup(uint64_t id);
/* Resolve the model side of a stream capability, retained on success. */
extern int virt_console_from_stream(struct file *stream, virt_console **out);
/*
 * Bytes the clients typed, for the model. 0 with *read 0 is end of file,
 * EAGAIN when nonblock and there is nothing, ETIMEDOUT for a wait that
 * ran out. A wait is interruptible.
 */
extern int virt_console_read(virt_console*console,void*data,size_t size,
	size_t*read,bool nonblock,uint64_t timeout_ms);
/*
 * Guest output to every attachment. A client that cannot keep up keeps
 * its newest bytes and loses the oldest, which are counted: a model never
 * blocks on a host stream.
 */
extern int virt_console_write(virt_console*console,const void*data,
	size_t size,size_t*written);
/* Whether a model read would get bytes, and whether the endpoint ended. */
extern bool virt_console_input_ready(virt_console*console);
extern bool virt_console_ended(virt_console*console);
/* End both directions, waking every waiter into end of file. */
extern void virt_console_stop(virt_console*console);
extern int virt_console_status(virt_console*console,ipcbus_writer*w);
/* The root ConsoleOpen action and the endpoint's own Attach and Stop. */
extern int virt_console_open_method(ipcbus_kcall*call,void*priv);
extern int virt_console_attach_method(ipcbus_kcall*call,void*priv);
extern int virt_console_stop_method(ipcbus_kcall*call,void*priv);

#endif
