/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TESTS_DRIVERS_TTY_STREAM_SELFTEST_PRIVATE_H
#define KERNEL_TESTS_DRIVERS_TTY_STREAM_SELFTEST_PRIVATE_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<termios.h>
#include<kernel/core/driver.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/tty/tty.h>
#include<kernel/tty/tty-stream.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>

typedef struct tty_test_fixture tty_test_fixture;
typedef struct tty_test_backing tty_test_backing;

typedef struct tty_test_wake{
	unsigned calls;
	unsigned after_close;
	bool active;
}tty_test_wake;

typedef struct tty_test_metrics{
	uint64_t received;
	pid_t reader;
	unsigned multiple_readers;
	unsigned active;
	unsigned waiters;
	unsigned cancels;
	unsigned bad_cancel_status;
	unsigned removes;
	unsigned removed_while_active;
	unsigned writes;
	unsigned drains;
	uint32_t last_write_flags;
	uint8_t last_write[64];
	size_t last_write_size;
	uint8_t output[512];
	size_t output_size;
}tty_test_metrics;

struct tty_test_backing{
	tty_test_fixture*owner;
	spinlock lock;
	wait_queue rx_wait;
	uint8_t rx[4096];
	size_t head;
	size_t count;
	bool hold_cancel;
	completion cancel_entered;
	completion cancel_release;
};

struct tty_test_fixture{
	device*backend;
	tty_test_backing*backing;
	tty_test_metrics metrics;
	file*files[2];
	tty_endpoint*endpoints[2];
	tty_rx_subscription*subscriptions[3];
	tty_test_wake wakes[3];
	uint64_t ids[2];
	uint64_t backend_id;
	mm_struct*mm;
};

extern unsigned tty_test_passed;
extern unsigned tty_test_failed;
extern bool tty_test_check(bool success,const char*description);
extern int tty_test_fixture_create(tty_test_fixture*fixture);
extern bool tty_test_fixture_destroy(tty_test_fixture*fixture);
extern int tty_test_feed(tty_test_fixture*fixture,const void*data,size_t length);
extern bool tty_test_wait_rx(tty_rx_subscription*subscription,size_t available,uint64_t dropped);
extern bool tty_test_expect_raw(tty_rx_subscription*subscription,const void*data,size_t length);
extern bool tty_test_expect_line(file*fo,const void*data,size_t length);
extern int tty_test_get_termios(tty_test_fixture*fixture,struct termios*termios);
extern int tty_test_set_termios(tty_test_fixture*fixture,const struct termios*termios);
extern void tty_test_reset_output(tty_test_fixture*fixture);
extern void tty_test_wake_callback(void*context);
extern int tty_test_remove(tty_test_fixture*fixture);
extern void tty_test_wait_queue(tty_test_fixture*fixture);

#endif
