/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_TTY_SERDEV_H
#define _KERNEL_TTY_SERDEV_H
#include<kernel/core/driver.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>

struct serdev_device;
struct serdev_controller;

struct serdev_device_ops{
	size_t(*receive_buf)(struct serdev_device*dev,const uint8_t*data,size_t count);
	void(*write_wakeup)(struct serdev_device*dev);
};

struct serdev_controller_ops{
	ssize_t(*write_buf)(struct serdev_controller*ctrl,const uint8_t*data,size_t count);
	int(*open)(struct serdev_controller*ctrl);
	int(*close)(struct serdev_controller*ctrl);
	unsigned(*set_baudrate)(struct serdev_controller*ctrl,unsigned baud);
	int(*set_flow_control)(struct serdev_controller*ctrl,bool enable);
	int(*set_rts)(struct serdev_controller*ctrl,bool enable);
	int(*wait_until_sent)(struct serdev_controller*ctrl,uint64_t timeout_ms);
};

struct serdev_controller{
	device dev;
	device*host;
	struct serdev_device*serdev;
	const struct serdev_controller_ops*ops;
	struct serdev_controller*next;
	mutex lock,receive_lock,lifecycle_lock;
	spinlock event_lock;
	bool registered,closing;
	/*
	 * Serdev core's own work for this controller: releasing a client its
	 * consumer left behind, with backoff (1 s doubling to 60 s), until done.
	 */
	delayed_work work;
	struct serdev_device*orphan;
	/*
	 * Each orphan has its own number; a release claims that number, so one
	 * release of an orphan runs at a time, and a new orphan never waits for
	 * the claim of an old one that is still finishing.
	 */
	uint64_t orphan_seq,claimed_seq;
	unsigned retry_ms;
	/*
	 * The tty bridge: a controller made for children (live or described)
	 * that no client uses after the final probe pass becomes a private tty,
	 * through a serdev-tty device under its host holding the free client.
	 */
	bool for_children;
	bool bridge_wanted;
	device*bridge;
	/* Serialises the bridge's attach, its teardown, DetachTty and removal. */
	mutex bridge_lock;
	/* The owner's reference and each lookup's; the last put frees it. */
	unsigned refs;
	/* Being removed: nothing arms its work any more. */
	bool removing;
	/* Root handed the UART on: no bridge until a later driver lets it go. */
	bool detached;
	/* A bridge that failed half-way: the work takes it down, then retries. */
	bool teardown;
};

struct serdev_device{
	device dev;
	struct serdev_controller*ctrl;
	const struct serdev_device_ops*ops;
	completion write_comp;
	mutex write_lock;
	/* The device that took this client; it, or its holder, releases it. */
	device*consumer;
	uint64_t dropped_on_close;
	bool opened;
	bool held;
	/* The release drained TX once; a retried release only retries the close. */
	bool drained;
};

extern struct serdev_controller*serdev_controller_alloc(device*host,device*parent,size_t size);
extern int serdev_controller_add(struct serdev_controller*ctrl);
extern int serdev_controller_remove(struct serdev_controller*ctrl);
extern void serdev_controller_put(struct serdev_controller*ctrl);
extern bool serdev_controller_has_children(device*host);
extern bool serdev_controller_attached(device*host);
extern struct serdev_device*serdev_device_alloc(struct serdev_controller*ctrl);
extern struct serdev_device*serdev_device_get(device*consumer);
extern struct serdev_device*serdev_device_get_from_node(device*consumer,of_node*controller);
extern int serdev_device_put(struct serdev_device*dev);
extern int serdev_device_open(struct serdev_device*dev);
extern int serdev_device_close(struct serdev_device*dev);
extern ssize_t serdev_device_write_buf(struct serdev_device*dev,const uint8_t*data,size_t count);
extern ssize_t serdev_device_write(struct serdev_device*dev,const uint8_t*data,size_t count,uint64_t timeout_ms);
extern unsigned serdev_device_set_baudrate(struct serdev_device*dev,unsigned baud);
extern int serdev_device_set_flow_control(struct serdev_device*dev,bool enable);
extern int serdev_device_set_rts(struct serdev_device*dev,bool enable);
extern int serdev_device_wait_until_sent(struct serdev_device*dev,uint64_t timeout_ms);
/*
 * Releasing a client, the one rule for every client: drain TX for up to
 * 100 ms (what is left is discarded and counted), close (retried on the next
 * call when it fails), then put, which succeeds only after the close.
 * Returns 0 once the client is gone.
 */
extern int serdev_device_release(struct serdev_device*dev);
/*
 * The caller takes over releasing the client beyond its consumer's unbind
 * (a power-off that must finish first). Otherwise serdev core releases a
 * client whose consumer unbinds, from its own retrying work.
 */
extern void serdev_device_hold(struct serdev_device*dev);
/* The device core: consumer was unbound (a failed probe or a remove). */
extern void serdev_consumer_unbound(device*consumer);
/* The registered controller of a UART host with a reference (serdev_controller_put()), or NULL. */
extern struct serdev_controller*serdev_controller_of_host(device*host);
/*
 * Hands a bridged UART on to a later driver: the bridge's tty goes away and
 * its client is released before it returns. ENOENT when the host has no
 * bridge. A failure leaves the rest to serdev core, which retries with
 * backoff; a later call resumes where it stopped.
 */
extern int serdev_detach_tty(device*host);
#ifdef CONFIG_FULL_SELFTEST
/* Selftest only: the final probe pass is over, as the probe-init hook says at boot. */
extern void serdev_test_boot_settled(void);
/* Selftest only: the next serdev_controller_add() fails with this error. */
extern void serdev_test_fail_next_add(int error);
/* Selftest only: release the controller's orphan as its work or an unbind would. */
extern void serdev_test_release_orphan(struct serdev_controller*c);
/* Selftest only: a release that put its client waits here, before dropping its claim. */
extern void serdev_test_pause_after_release(bool pause);
extern bool serdev_test_release_paused(void);
#endif
extern size_t serdev_controller_receive_buf(struct serdev_controller*ctrl,const uint8_t*data,size_t count);
extern void serdev_controller_write_wakeup(struct serdev_controller*ctrl);

static inline void*serdev_controller_get_drvdata(const struct serdev_controller*ctrl){return ctrl->dev.data;}
static inline void serdev_controller_set_drvdata(struct serdev_controller*ctrl,void*data){ctrl->dev.data=data;}
static inline void*serdev_device_get_drvdata(const struct serdev_device*dev){return dev->dev.data;}
static inline void serdev_device_set_drvdata(struct serdev_device*dev,void*data){dev->dev.data=data;}
/* Set callbacks before open; put requires exclusion from further client calls. */
static inline void serdev_device_set_client_ops(struct serdev_device*dev,const struct serdev_device_ops*ops){dev->ops=ops;}
#endif
