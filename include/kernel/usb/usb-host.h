/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_USB_HOST_H
#define _KERNEL_USB_HOST_H

#include<kernel/usb/usb-common.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef void(*usb_complete_fn)(usb_urb*urb);
struct usb_iso_packet_descriptor{
	size_t offset;
	size_t length;
	size_t actual_length;
	int status;
};

struct usb_urb{
	/* Kept before fields reset by fill so worker refills cannot undo poison. */
	bool poisoned;
	unsigned reject;
	unsigned use_count;
	unsigned owner_count;
	unsigned api_count;
	unsigned poison_count;
	wait_queue idle_wait;
	bool free_pending;
	usb_device*dev;
	usb_endpoint*endpoint;
	usb_transfer_type type;
	uint8_t endpoint_address;
	usb_ctrlrequest setup_packet;
	void*transfer_buffer;
	size_t transfer_buffer_length;
	size_t actual_length;
	unsigned interval;
	unsigned stream_id;
	unsigned transfer_flags;
	unsigned start_frame;
	unsigned number_of_packets;
	unsigned error_count;
	unsigned timeout_ms;
	int status;
	usb_complete_fn complete;
	void*context;
	usb_hcd*hcd;
	usb_urb*active_next;
	usb_iso_packet_descriptor*iso_frame_desc;
	usb_iso_packet_descriptor*iso_storage;
	unsigned iso_capacity;
	spinlock state_lock;
	bool submitted;
	bool cancel_requested;
	bool allocated;
};

struct usb_hcd_ops{
	int(*start)(usb_hcd*hcd);
	void(*stop)(usb_hcd*hcd);
	int(*submit_urb)(usb_hcd*hcd,usb_urb*urb);
	int(*reset_device)(usb_hcd*hcd,usb_device*udev);
	int(*configure_hub)(usb_hcd*hcd,usb_device*udev,unsigned ports,unsigned tt_think_time,bool multi_tt);
	int(*scan_ports)(usb_hcd*hcd);
	/* alloc_streams returns a positive stream count or a negative errno. */
	int(*alloc_streams)(usb_hcd*hcd,usb_device*udev,usb_endpoint**endpoints,unsigned endpoint_count,unsigned stream_count);
	int(*free_streams)(usb_hcd*hcd,usb_device*udev,usb_endpoint**endpoints,unsigned endpoint_count);
	void(*free_device)(usb_hcd*hcd,usb_device*udev);
	bool parallel_urbs;
};

struct usb_hcd{
	usb_bus bus;
	const usb_hcd_ops*ops;
	struct device*dev;
	void*data;
	mutex io_lock;
	mutex scan_lock;
	task*scan_owner;
	spinlock state_lock;
	wait_queue poll_wait;
	wait_queue event_wait;
	task*poll_task;
	usb_urb*active_urb;
	unsigned submitters;
	unsigned enumerators;
	unsigned event_notifiers;
	spinlock notifier_lock;
	bool event_admission;
	usb_hcd*next;
	bool started;
	bool stopping;
	bool poll_stopping;
	bool handoff_closed;
};

extern int usb_register_hcd(usb_hcd*hcd);
extern int usb_unregister_hcd(usb_hcd*hcd);
extern int usb_rescan_hcd(usb_hcd*hcd);
extern int usb_rescan_parent_hcd(struct device*dev);
extern int usb_hcd_scan_lock(usb_hcd*hcd);
extern int usb_hcd_scan_trylock(usb_hcd*hcd);
extern void usb_hcd_scan_unlock(usb_hcd*hcd);
/* Reversible publication gate; existing URBs and their DMA storage stay owned. */
extern int usb_hcd_handoff_close(usb_hcd*hcd);
extern void usb_hcd_handoff_resume(usb_hcd*hcd);
extern usb_device*usb_alloc_device(usb_bus*bus,usb_device*parent,unsigned port,usb_speed speed);
extern void usb_free_device(usb_device*udev);
extern usb_device*usb_get_device(usb_device*udev);
extern void usb_put_device(usb_device*udev);
extern int usb_register_device(usb_device*udev);
extern int usb_unregister_device(usb_device*udev);
extern usb_device*usb_find_device(usb_bus*bus,uint8_t address);
extern usb_device*usb_find_port_device(usb_bus*bus,usb_device*parent,unsigned port);
extern bool usb_device_is_registered(const usb_device*udev);
#ifdef CONFIG_MODULES
extern int usb_modalias_snapshot(char*buffer,size_t stride,size_t capacity,size_t*count);
#endif
extern bool usb_port_is_registered(usb_bus*bus,usb_device*parent,unsigned port);

extern void usb_init_urb(usb_urb*urb);
/* Allocated URBs start with one owner reference; get requires a live reference. */
extern usb_urb*usb_alloc_urb(void);
extern usb_urb*usb_alloc_iso_urb(unsigned packets);
extern usb_urb*usb_get_urb(usb_urb*urb);
/* Drop one owner reference; final release waits for active submissions and APIs. */
extern void usb_free_urb(usb_urb*urb);
extern void usb_fill_control_urb(usb_urb*urb,usb_device*udev,const usb_ctrlrequest*setup,void*data,size_t len,usb_complete_fn complete,void*context);
extern void usb_fill_bulk_urb(usb_urb*urb,usb_device*udev,uint8_t endpoint,void*data,size_t len,usb_complete_fn complete,void*context);
extern void usb_fill_int_urb(usb_urb*urb,usb_device*udev,uint8_t endpoint,void*data,size_t len,unsigned interval,usb_complete_fn complete,void*context);
extern int usb_fill_iso_urb(
	usb_urb*urb,usb_device*udev,uint8_t endpoint,void*data,size_t len,usb_iso_packet_descriptor*packets,
	unsigned packet_count,unsigned interval,unsigned start_frame,unsigned flags,usb_complete_fn complete,void*context
);
/* Caller keeps URB storage alive; allocated URBs need an owner reference. */
extern int usb_submit_urb(usb_urb*urb);
extern int usb_cancel_urb(usb_urb*urb);
#ifdef CONFIG_FULL_SELFTEST
extern void usb_test_cancel_device_urbs(usb_device*device);
/*
 * Test-only transfer gate. An HCD calls usb_test_gate_enter() after the first
 * TRB and its chain are staged but before it publishes the transfer. The first
 * matching URB sleeps until released, cancelled or timed out. A NULL reader
 * matches any submitter, as block I/O is dispatched by a queue worker.
 * usb_test_gate_unregister() drains in-flight callbacks before returning and
 * must not be called with the gate lock held.
 */
typedef void(*usb_test_event_fn)(void*private,const char*event,usb_urb*urb);
extern int usb_test_event_register(usb_test_event_fn callback,void*private);
extern int usb_test_event_unregister(usb_test_event_fn callback);
extern int usb_test_event_unregister_all(void);
extern bool usb_test_event_wait_unregistered(unsigned timeout_ms);
extern bool usb_test_event_idle(void);
extern int usb_test_gate_arm(
	usb_device*device,task*reader,usb_transfer_type type,
	uint8_t endpoint_address,bool in,size_t length,unsigned timeout_ms
);
extern bool usb_test_gate_wait_entered(unsigned timeout_ms);
extern bool usb_test_gate_staged(void);
extern int usb_test_gate_result(void);
extern void usb_test_gate_release(int result);
extern int usb_test_gate_cancel(void);
extern bool usb_test_gate_cancel_started(unsigned timeout_ms);
extern void usb_test_gate_cancel_hold(void);
extern void usb_test_gate_cancel_release(void);
extern void usb_test_gate_disarm(void);
extern bool usb_test_gate_disarmed(void);
extern int usb_test_gate_unregister(void);
extern int usb_test_gate_enter(usb_urb*urb,bool staged);
#endif
/*
 * Sleepable: cancel an URB and wait until its completion callback has
 * returned. The caller must keep the URB storage alive throughout this call;
 * allocated URBs need an owner reference. It must not be called from that
 * callback or another atomic context.
 */
extern void usb_kill_urb(usb_urb*urb);
/*
 * Sleepable like usb_kill_urb: cancel and wait for the URB to become idle,
 * then keep submissions rejected with EPERM until usb_unpoison_urb. Calls
 * must be balanced; the caller must keep the URB storage alive throughout
 * each call, and allocated URBs need an owner reference. It cannot be called
 * from the completion callback or atomic context.
 */
extern void usb_poison_urb(usb_urb*urb);
extern void usb_unpoison_urb(usb_urb*urb);
extern bool usb_urb_cancelled(const usb_urb*urb);
extern void usb_hcd_notify_event(usb_hcd*hcd,bool port_change);
#ifdef CONFIG_FULL_SELFTEST
typedef void(*usb_hcd_notify_test_hook)(usb_hcd*hcd,void*private);
extern void usb_hcd_set_notify_test_hook(usb_hcd_notify_test_hook hook,void*private);
extern void usb_hcd_set_unregister_test_hook(usb_hcd_notify_test_hook hook,void*private);
#endif
extern int usb_control_msg(usb_device*udev,uint8_t request_type,uint8_t request,uint16_t value,uint16_t index,void*data,size_t len,size_t*actual);
extern int usb_bulk_msg(usb_device*udev,uint8_t endpoint,void*data,size_t len,size_t*actual);
extern int usb_interrupt_msg(usb_device*udev,uint8_t endpoint,void*data,size_t len,unsigned interval,size_t*actual);
extern int usb_get_descriptor(usb_device*udev,uint8_t type,uint8_t index,void*data,size_t len,size_t*actual);
extern int usb_string(usb_device*udev,uint8_t index,char*out,size_t size);
extern int usb_set_configuration(usb_device*udev,uint8_t configuration);
extern int usb_clear_halt(usb_device*udev,uint8_t endpoint);
extern int usb_reset_device(usb_device*udev);
/* Returns a positive stream count or a negative errno. */
extern int usb_alloc_streams(usb_interface*interface,usb_endpoint**endpoints,unsigned endpoint_count,unsigned stream_count);
extern int usb_free_streams(usb_interface*interface,usb_endpoint**endpoints,unsigned endpoint_count);
extern int usb_configure_hub(usb_device*udev,unsigned ports,unsigned tt_think_time,bool multi_tt);
extern int usb_enumerate_device(usb_hcd*hcd,usb_device*parent,unsigned port,usb_speed speed,usb_device**out);

#ifdef __cplusplus
}
#endif
#endif
