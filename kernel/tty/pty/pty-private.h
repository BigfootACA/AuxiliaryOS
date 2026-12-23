#ifndef KERNEL_TTY_PTY_PTY_PRIVATE_H
#define KERNEL_TTY_PTY_PTY_PRIVATE_H

#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<termios.h>
#include <list.h>
#include <kernel/core/spinlock.h>
#include <kernel/task/sync.h>
#include <kernel/fs/filesystem.h>
#include <kernel/mm/vma.h>
#include <kernel/task/poll.h>
#include <kernel/task/task.h>
#include <kernel/task/task-api.h>

#define PTY_COUNT 256
#define PTY_INPUT_SIZE 4096
#define PTY_OUTPUT_SIZE 8192
#define PTY_MASTER_MAJOR 5
#define PTY_MASTER_MINOR 2
#define PTY_SLAVE_MAJOR 136

#define PTY_HAS_WRITE_USER 1

typedef struct pty_input_event{
	uint8_t value;
	bool eof;
	bool eol;
	bool push;
}pty_input_event;

typedef struct pty_pair{
	list node;
	spinlock lock;
	wait_queue input_wait;
	wait_queue input_space_wait;
	wait_queue output_wait;
	wait_queue output_space_wait;
	wait_queue state_wait;
	mutex output_write_lock;
	struct termios termios;
	struct winsize winsize;
	unsigned index;
	unsigned refs;
	unsigned slave_opens;
	pid_t session;
	pid_t foreground;
	bool master_live;
	bool slave_ever_opened;
	bool slave_locked;
	bool node_registered;
	/* The application that opened the master; its user may run others. */
	task_app_owner owner;
	pty_input_event input[PTY_INPUT_SIZE];
	size_t input_head;
	size_t input_count;
	uint8_t output[PTY_OUTPUT_SIZE];
	size_t output_head;
	size_t output_count;
}pty_pair;

extern spinlock pty_lock;
extern list*pty_pairs;
extern bool pty_indices[PTY_COUNT];
extern bool pty_initialized;
extern const file_operations pty_master_ops;

extern void pty_pair_defaults(pty_pair*p,unsigned index);
extern void pty_pair_put(pty_pair*p);
extern bool pty_input_canonical_ready(const pty_pair*p);
extern bool pty_slave_read_ready(const pty_pair*p);
extern size_t pty_input_readable(const pty_pair*p);
extern int pty_stream_pos(file*fo,off_t pos);
extern int pty_stream_get_pos(file*fo,off_t*pos);
extern int pty_stream_get_size(file*fo,size_t*size);
extern int pty_master_read(
	file*fo,void*buffer,size_t length,size_t*reads,off_t*pos
);
extern int pty_master_write(
	file*fo,const void*buffer,size_t length,size_t*writes,off_t*pos
);
extern int pty_slave_read(file *fo, void *buffer, size_t length, size_t *reads,
			  off_t *pos);
extern int pty_slave_write(file *fo, const void *buffer, size_t length,
			   size_t *writes, off_t *pos);
extern int pty_slave_write_user(file *fo, mm_struct *mm, uintn_t buffer,
				size_t length, size_t *writes);
extern int pty_master_ioctl(file *fo, uint64_t action, uint64_t value,
			    mm_struct *mm, intn_t *result);
extern int pty_slave_ioctl(file *fo, uint64_t action, uint64_t value,
			   mm_struct *mm, intn_t *result);
extern uint32_t pty_master_poll(file *fo, poll_table *table);
extern uint32_t pty_slave_poll(file *fo, poll_table *table);

#endif
