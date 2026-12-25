/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_USB_GADGET_H
#define _KERNEL_USB_GADGET_H

#include<kernel/usb/usb-common.h>

#ifdef __cplusplus
extern "C"{
#endif

#define USB_GADGET_DELAYED_STATUS 0x7fff

/*
 * Cache maintenance for a transfer covers whole lines, so a DMA buffer inside a
 * larger object shares none with its neighbours. 128 covers the longest line.
 */
#define USB_DMA_ALIGN 128
#define usb_dma_aligned cdecl_attr(aligned(USB_DMA_ALIGN))
#define USB_DMA_OWN_LINES(type,member,next) static_assert( \
	!(offsetof(type,member)%USB_DMA_ALIGN)&&!(offsetof(type,next)%USB_DMA_ALIGN), \
	#type "." #member " shares a cache line")

typedef void(*usb_request_complete_fn)(usb_ep*ep,usb_request*request);
struct usb_request{
	usb_ep*ep;
	void*buf;
	dma_addr_t dma;
	size_t length;
	size_t actual;
	unsigned stream_id;
	unsigned frame_number;
	int status;
	usb_request_complete_fn complete;
	void*context;
	list queue;
	bool zero;
	bool short_not_ok;
	bool no_interrupt;
	bool dma_mapped;
	bool queued;
	bool allocated;
	bool completion_tracked;
	uint64_t queued_at;
	/* Optional controller descriptor size limit; zero uses the driver default. */
	size_t max_segment;
};

struct usb_ep_caps{
	bool type_control;
	bool type_iso;
	bool type_bulk;
	bool type_int;
	bool dir_in;
	bool dir_out;
};

struct usb_ep_ops{
	int(*enable)(usb_ep*ep,const usb_endpoint_descriptor*desc,const usb_ss_endpoint_comp_descriptor*comp_desc);
	int(*disable)(usb_ep*ep);
	usb_request*(*alloc_request)(usb_ep*ep);
	void(*free_request)(usb_ep*ep,usb_request*request);
	int(*queue)(usb_ep*ep,usb_request*request);
	int(*dequeue)(usb_ep*ep,usb_request*request);
	int(*set_halt)(usb_ep*ep,bool value);
	int(*set_wedge)(usb_ep*ep);
	int(*fifo_status)(usb_ep*ep);
	void(*fifo_flush)(usb_ep*ep);
	/* Allocate DMA storage owned by the request until free_request. */
	int(*alloc_buffer)(usb_ep*ep,usb_request*request,size_t size);
};

struct usb_ep{
	const char*name;
	const usb_ep_ops*ops;
	usb_gadget*gadget;
	const usb_endpoint_descriptor*desc;
	const usb_ss_endpoint_comp_descriptor*comp_desc;
	usb_ep_caps caps;
	usb_ep*next;
	void*driver_data;
	uint16_t maxpacket;
	uint16_t maxpacket_limit;
	uint16_t max_streams;
	uint8_t address;
	uint8_t mult;
	uint8_t maxburst;
	/* Largest bMaxBurst the controller's FIFOs back at SuperSpeed, zero if unknown. */
	uint8_t maxburst_limit;
	bool enabled;
	bool claimed;
	bool halted;
	bool wedged;
};

#define USB_DEFAULT_BESL_UNSPECIFIED 0xffU

struct usb_dcd_config_params {
	uint8_t besl_baseline;
	uint8_t besl_deep;
	uint8_t bU1devExitLat;
	uint16_t bU2DevExitLat;
};

/*
 * The current every configuration declares. e14dd2c886 caps it below the USB
 * 2.0/3.x maxima until those enumerate behind 100 mA hub ports everywhere.
 */
#define USB_GADGET_CONFIG_POWER_MA 100U
/* The USB 2.0 suspend limit. */
#define USB_GADGET_SUSPEND_POWER_MA 2U

struct usb_gadget_ops {
	void (*get_config_params)(usb_gadget *gadget, struct usb_dcd_config_params *params);
	int(*get_frame)(usb_gadget*gadget);
	int(*wakeup)(usb_gadget*gadget);
	int(*set_selfpowered)(usb_gadget*gadget,bool selfpowered);
	int(*vbus_session)(usb_gadget*gadget,bool active);
	int(*vbus_draw)(usb_gadget*gadget,unsigned milliamps);
	int(*pullup)(usb_gadget*gadget,bool connected);
	int(*udc_start)(usb_gadget*gadget,usb_gadget_driver*driver);
	int(*udc_stop)(usb_gadget*gadget);
};

struct usb_gadget{
	const char*name;
	const usb_gadget_ops*ops;
	device*parent;
	usb_ep*ep0;
	usb_ep*endpoints;
	usb_gadget_driver*driver;
	usb_speed speed;
	usb_speed max_speed;
	usb_speed controller_max_speed;
	usb_device_state state;
	usb_device_state state_before_suspend;
	mutex lock;
	spinlock state_lock;
	wait_queue callback_wait;
	usb_ctrlrequest delayed_status_request;
	void*driver_data;
	void*controller_data;
	usb_gadget*next;
	uint8_t configuration;
	uint8_t interface_alt[USB_MAX_INTERFACES];
	unsigned milliamps;
	unsigned callback_users;
	bool registered;
	bool starting;
	bool started;
	bool unregistering;
	bool connected;
	bool deactivated;
	bool lpm_capable;
	bool selfpowered;
	bool remote_wakeup;
	bool suspended;
	bool u1_enabled;
	bool u2_enabled;
	bool ltm_enabled;
	bool delayed_status_pending;
};

typedef int(*usb_gadget_bind_fn)(usb_gadget*gadget,usb_gadget_driver*driver);
typedef void(*usb_gadget_unbind_fn)(usb_gadget*gadget);
typedef int(*usb_gadget_setup_fn)(usb_gadget*gadget,const usb_ctrlrequest*request);
typedef void(*usb_gadget_event_fn)(usb_gadget*gadget);
struct usb_gadget_driver{
	const char*name;
	const char*udc_name;
	usb_speed max_speed;
	usb_gadget_bind_fn bind;
	usb_gadget_unbind_fn unbind;
	usb_gadget_setup_fn setup;
	usb_gadget_event_fn disconnect;
	usb_gadget_event_fn suspend;
	usb_gadget_event_fn resume;
	usb_gadget_event_fn reset;
	void(*endpoint_cleared)(usb_gadget*gadget,usb_ep*ep);
	usb_gadget*gadget;
	usb_gadget_driver*next;
	bool registered;
	bool binding;
	bool bound;
	bool unregistering;
};

extern int usb_add_gadget_udc(device*parent,usb_gadget*gadget);
extern int usb_del_gadget_udc(usb_gadget*gadget);
extern int usb_gadget_register_driver(usb_gadget_driver*driver);
extern int usb_gadget_unregister_driver(usb_gadget_driver*driver);
/* The link of the controller driver is bound to; NOTATTACHED without one. */
extern usb_device_state usb_gadget_link_state(usb_gadget_driver*driver,usb_speed*speed);
/* notify runs in the controller's event context and must not wait. */
extern void usb_gadget_link_notify(void(*notify)(void));
extern int usb_gadget_connect(usb_gadget*gadget);
extern int usb_gadget_disconnect(usb_gadget*gadget);
/*
 * Take the pull-up away for off_ms and give it back, all under the gadget
 * lock: a connected, started gadget whose host never sent it a SETUP.
 * prepare, if given, runs under the lock first and may cancel with an error.
 */
extern int usb_gadget_soft_reconnect(usb_gadget*gadget,unsigned off_ms,
	int(*prepare)(usb_gadget*gadget,void*context),void*context);
extern int usb_gadget_activate(usb_gadget*gadget);
extern int usb_gadget_deactivate(usb_gadget*gadget);
extern int usb_gadget_wakeup(usb_gadget*gadget);
extern int usb_gadget_set_selfpowered(usb_gadget*gadget,bool selfpowered);
extern int usb_gadget_vbus_session(usb_gadget*gadget,bool active);
extern int usb_gadget_vbus_draw(usb_gadget*gadget,unsigned milliamps);
/* The current a configuration declares at the gadget's speed. */
extern unsigned usb_gadget_config_power(const usb_gadget*gadget);
extern int usb_gadget_frame_number(usb_gadget*gadget);
extern void usb_gadget_set_state(usb_gadget*gadget,usb_device_state state);
extern void usb_gadget_udc_disconnect(usb_gadget*gadget);
extern void usb_gadget_udc_reset(usb_gadget*gadget);
extern void usb_gadget_udc_suspend(usb_gadget*gadget);
extern void usb_gadget_udc_resume(usb_gadget*gadget);
extern int usb_gadget_dispatch_setup(
	usb_gadget*gadget,const usb_ctrlrequest*request,void*response,size_t capacity,
	size_t*response_length,bool*internal_response
);
extern int usb_gadget_complete_delayed_status(usb_gadget*gadget,int status);

extern int usb_ep_enable(usb_ep*ep,const usb_endpoint_descriptor*desc,const usb_ss_endpoint_comp_descriptor*comp_desc);
extern int usb_ep_disable(usb_ep*ep);
extern usb_request*usb_ep_alloc_request(usb_ep*ep);
extern void usb_ep_free_request(usb_ep*ep,usb_request*request);
extern int usb_ep_queue(usb_ep*ep,usb_request*request);
extern int usb_ep_dequeue(usb_ep*ep,usb_request*request);
extern int usb_ep_set_halt(usb_ep*ep,bool value);
extern int usb_ep_set_wedge(usb_ep*ep);
extern int usb_ep_fifo_status(usb_ep*ep);
extern void usb_ep_fifo_flush(usb_ep*ep);
extern usb_ep*usb_gadget_find_ep(usb_gadget*gadget,uint8_t address);
extern bool usb_gadget_begin_request_completion(usb_request*request);
extern void usb_gadget_giveback_request(usb_ep*ep,usb_request*request,int status,size_t actual);

#ifdef __cplusplus
}
#endif
#endif
