/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TTY_CORE_TTY_PRIVATE_H
#define KERNEL_TTY_CORE_TTY_PRIVATE_H

#include<defines.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/tty/tty-stream.h>
#include<kernel/fs/filesystem.h>
#include<termios.h>

extern void tty_console_requested(char*requested,size_t size);
extern device*tty_console_choose(device*selected,device*boot,device*stdout_port,device*physical,device*first);

typedef struct tty_port{
	list node;
	device*backend;
	uint64_t id;
	char backend_name[64];
	char driver_name[64];
	unsigned references;
	unsigned aliases;
	unsigned in_flight;
	unsigned subscriber_count;
	bool input_capable;
	bool output_capable;
	struct termios termios;
	struct winsize winsize;
	spinlock lock;
	wait_queue wait;
	wait_queue receiver_wait;
	wait_queue idle_wait;
	pid_t session;
	pid_t foreground;
	char input[1024];
	size_t input_len;
	size_t input_pos;
	size_t canonical_start;
	uint16_t lines[1025];
	unsigned line_head;
	unsigned line_count;
	bool input_ready;
	bool receiver_started;
	bool receiver_starting;
	bool disconnected;
	bool removing;
	list*subscribers;
}tty_port;

struct tty_endpoint{
	list node;
	tty_port*port;
	uint64_t id;
	uint64_t generation;
	dev_t dev;
	char name[TTY_STREAM_NAME_MAX];
	unsigned references;
	bool console;
	bool published;
	bool devfs_registered;
};

extern list*tty_ports;
extern spinlock tty_ports_lock;
extern const file_operations tty_ops;
extern void tty_port_init(tty_port*port,device*backend);
extern void tty_port_ref(tty_port*port);
extern void tty_port_put(tty_port*port);
extern void tty_inventory_port_changed(tty_port*port);
extern bool tty_endpoint_find(const char*name,device**backend);
extern device*tty_console_port_next(uint64_t*id);
extern int tty_unregister_port(device*backend);
extern int tty_backend_enter(tty_port*port,device**backend);
extern void tty_backend_exit(tty_port*port);
extern int tty_start_receiver(tty_port*port);
extern void tty_input_reset(tty_port*port);
extern void tty_rebuild_lines(tty_port*port);
extern void tty_rx_publish_locked(tty_port*port,uint8_t byte);
extern void tty_rx_disconnect_locked(tty_port*port);

extern int tty_register_port(const char*name,unsigned major_no,unsigned minor_no,device*backend);

#endif
