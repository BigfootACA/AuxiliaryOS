/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _KERNEL_DRIVERS_USB_MUSB_H
#define _KERNEL_DRIVERS_USB_MUSB_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/core/irq-thread.h>
#include<kernel/soc/phy.h>
#include<kernel/usb/usb.h>
#include<kernel/soc/clock.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>
#include"../host/hcd-platform.h"

#define SUNXI_MUSB_MAX_EPS              6U
#define SUNXI_MUSB_MAX_GADGET_EPS       ((SUNXI_MUSB_MAX_EPS-1U)*2U)
#define SUNXI_MUSB_FIFO_BYTES           512U
#define SUNXI_MUSB_EP0_FIFO_BYTES       64U
#define SUNXI_MUSB_FRAME_MASK           0x7ffU

#define SUNXI_MUSB_POWER                0x0040U
#define SUNXI_MUSB_DEVCTL               0x0041U
#define SUNXI_MUSB_INDEX                0x0042U
#define SUNXI_MUSB_VEND0                0x0043U
#define SUNXI_MUSB_INTRTX               0x0044U
#define SUNXI_MUSB_INTRRX               0x0046U
#define SUNXI_MUSB_INTRTXE              0x0048U
#define SUNXI_MUSB_INTRRXE              0x004aU
#define SUNXI_MUSB_INTRUSB              0x004cU
#define SUNXI_MUSB_INTRUSBE             0x0050U
#define SUNXI_MUSB_FRAME                0x0054U
#define SUNXI_MUSB_EPREGS               0x0080U
#define SUNXI_MUSB_TXFIFOSZ             0x0090U
#define SUNXI_MUSB_TXFIFOADD            0x0092U
#define SUNXI_MUSB_RXFIFOSZ             0x0094U
#define SUNXI_MUSB_RXFIFOADD            0x0096U
#define SUNXI_MUSB_TXFUNCADDR           0x0098U
#define SUNXI_MUSB_TXHUBADDR            0x009aU
#define SUNXI_MUSB_TXHUBPORT            0x009bU
#define SUNXI_MUSB_RXFUNCADDR           0x009cU
#define SUNXI_MUSB_RXHUBADDR            0x009eU
#define SUNXI_MUSB_RXHUBPORT            0x009fU
#define SUNXI_MUSB_CONFIGDATA           0x00c0U

#define MUSB_EP_TXMAXP                  0x00U
#define MUSB_EP_TXCSR                   0x02U
#define MUSB_EP_CSR0                    MUSB_EP_TXCSR
#define MUSB_EP_RXMAXP                  0x04U
#define MUSB_EP_RXCSR                   0x06U
#define MUSB_EP_RXCOUNT                 0x08U
#define MUSB_EP_COUNT0                  MUSB_EP_RXCOUNT
#define MUSB_EP_TXTYPE                  0x0cU
#define MUSB_EP_NAKLIMIT0               0x0dU
#define MUSB_EP_TXINTERVAL              0x0dU
#define MUSB_EP_RXTYPE                  0x0eU
#define MUSB_EP_RXINTERVAL              0x0fU

#define MUSB_POWER_ISOUPDATE            0x80U
#define MUSB_POWER_SOFTCONN             0x40U
#define MUSB_POWER_HSENAB               0x20U
#define MUSB_POWER_HSMODE               0x10U
#define MUSB_POWER_RESET                0x08U
#define MUSB_POWER_RESUME               0x04U
#define MUSB_POWER_SUSPENDM             0x02U
#define MUSB_POWER_ENSUSPEND            0x01U

#define MUSB_INTR_SUSPEND               0x01U
#define MUSB_INTR_RESUME                0x02U
#define MUSB_INTR_RESET                 0x04U
#define MUSB_INTR_BABBLE                0x04U
#define MUSB_INTR_SOF                   0x08U
#define MUSB_INTR_CONNECT               0x10U
#define MUSB_INTR_DISCONNECT            0x20U
#define MUSB_INTR_SESSREQ               0x40U
#define MUSB_INTR_VBUSERROR             0x80U

#define MUSB_DEVCTL_BDEVICE             0x80U
#define MUSB_DEVCTL_FSDEV               0x40U
#define MUSB_DEVCTL_LSDEV               0x20U
#define MUSB_DEVCTL_VBUS                0x18U
#define MUSB_DEVCTL_HM                  0x04U
#define MUSB_DEVCTL_HR                  0x02U
#define MUSB_DEVCTL_SESSION             0x01U

#define MUSB_CSR0_FLUSHFIFO             0x0100U
#define MUSB_CSR0_TXPKTRDY              0x0002U
#define MUSB_CSR0_RXPKTRDY              0x0001U
#define MUSB_CSR0_P_SVDSETUPEND         0x0080U
#define MUSB_CSR0_P_SVDRXPKTRDY         0x0040U
#define MUSB_CSR0_P_SENDSTALL           0x0020U
#define MUSB_CSR0_P_SETUPEND            0x0010U
#define MUSB_CSR0_P_DATAEND             0x0008U
#define MUSB_CSR0_P_SENTSTALL           0x0004U
#define MUSB_CSR0_H_DIS_PING            0x0800U
#define MUSB_CSR0_H_WR_DATATOGGLE       0x0400U
#define MUSB_CSR0_H_DATATOGGLE          0x0200U
#define MUSB_CSR0_H_NAKTIMEOUT          0x0080U
#define MUSB_CSR0_H_STATUSPKT           0x0040U
#define MUSB_CSR0_H_REQPKT              0x0020U
#define MUSB_CSR0_H_ERROR               0x0010U
#define MUSB_CSR0_H_SETUPPKT            0x0008U
#define MUSB_CSR0_H_RXSTALL             0x0004U

#define MUSB_TXCSR_AUTOSET              0x8000U
#define MUSB_TXCSR_P_ISO                0x4000U
#define MUSB_TXCSR_MODE                 0x2000U
#define MUSB_TXCSR_DMAENAB              0x1000U
#define MUSB_TXCSR_FRCDATATOG           0x0800U
#define MUSB_TXCSR_DMAMODE              0x0400U
#define MUSB_TXCSR_H_WR_DATATOGGLE      0x0200U
#define MUSB_TXCSR_H_DATATOGGLE         0x0100U
#define MUSB_TXCSR_P_INCOMPTX           0x0080U
#define MUSB_TXCSR_H_NAKTIMEOUT         0x0080U
#define MUSB_TXCSR_CLRDATATOG           0x0040U
#define MUSB_TXCSR_P_SENTSTALL          0x0020U
#define MUSB_TXCSR_H_RXSTALL            0x0020U
#define MUSB_TXCSR_P_SENDSTALL          0x0010U
#define MUSB_TXCSR_FLUSHFIFO            0x0008U
#define MUSB_TXCSR_P_UNDERRUN           0x0004U
#define MUSB_TXCSR_H_ERROR              0x0004U
#define MUSB_TXCSR_FIFONOTEMPTY         0x0002U
#define MUSB_TXCSR_TXPKTRDY             0x0001U

#define MUSB_RXCSR_AUTOCLEAR            0x8000U
#define MUSB_RXCSR_P_ISO                0x4000U
#define MUSB_RXCSR_H_AUTOREQ            0x4000U
#define MUSB_RXCSR_DMAENAB              0x2000U
#define MUSB_RXCSR_DISNYET              0x1000U
#define MUSB_RXCSR_DMAMODE              0x0800U
#define MUSB_RXCSR_H_WR_DATATOGGLE      0x0400U
#define MUSB_RXCSR_H_DATATOGGLE         0x0200U
#define MUSB_RXCSR_INCOMPRX             0x0100U
#define MUSB_RXCSR_CLRDATATOG           0x0080U
#define MUSB_RXCSR_P_SENTSTALL          0x0040U
#define MUSB_RXCSR_H_RXSTALL            0x0040U
#define MUSB_RXCSR_P_SENDSTALL          0x0020U
#define MUSB_RXCSR_H_REQPKT             0x0020U
#define MUSB_RXCSR_FLUSHFIFO            0x0010U
#define MUSB_RXCSR_DATAERROR            0x0008U
#define MUSB_RXCSR_P_OVERRUN            0x0004U
#define MUSB_RXCSR_H_ERROR              0x0004U
#define MUSB_RXCSR_FIFOFULL             0x0002U
#define MUSB_RXCSR_RXPKTRDY             0x0001U

#define MUSB_TYPE_SPEED_HIGH            0x40U
#define MUSB_TYPE_SPEED_FULL            0x80U
#define MUSB_TYPE_SPEED_LOW             0xc0U
#define MUSB_HUBADDR_MULTI_TT           0x80U

#define SUNXI_MUSB_CONFIGDATA_HBRXE     0x10U
#define SUNXI_MUSB_CONFIGDATA_HBTXE     0x08U
#define SUNXI_MUSB_CONFIGDATA_FALLBACK  0xdeU

typedef struct sunxi_musb sunxi_musb;
typedef struct sunxi_musb_ep sunxi_musb_ep;
typedef struct sunxi_musb_request sunxi_musb_request;

typedef struct sunxi_musb_cfg{
	unsigned num_eps;
	bool has_sram;
	bool has_reset;
	bool no_configdata;
}sunxi_musb_cfg;

typedef enum sunxi_musb_ep0_state{
	SUNXI_MUSB_EP0_DISCONNECTED,
	SUNXI_MUSB_EP0_SETUP,
	SUNXI_MUSB_EP0_DATA_IN,
	SUNXI_MUSB_EP0_DATA_OUT,
	SUNXI_MUSB_EP0_STATUS_IN,
	SUNXI_MUSB_EP0_STATUS_OUT,
}sunxi_musb_ep0_state;

struct sunxi_musb_request{
	usb_request request;
	sunxi_musb_ep*endpoint;
	sunxi_musb_request*done_next;
	size_t done_actual;
	int done_status;
	bool zero_sent;
};

struct sunxi_musb_ep{
	usb_ep ep;
	sunxi_musb*controller;
	list_queue requests;
	char name[24];
	size_t packet_pending;
	size_t transfer_limit;
	unsigned number;
	uint16_t hw_maxpacket;
	uint8_t type;
	bool direction_in;
	bool tx_pending;
	bool configured;
};

typedef struct sunxi_musb_device_state{
	uint16_t toggle[2];
	unsigned hub_ports;
	unsigned tt_think_time;
	bool multi_tt;
}sunxi_musb_device_state;

struct sunxi_musb{
	device*dev;
	const sunxi_musb_cfg*cfg;
	uint8_t*base;
	size_t length;
	spinlock lock;
	mutex role_lock;
	usb_hcd_resources resources;
	phy*usb_phy;
	usb_role_switch*role_switch;
	task*role_task;
	wait_queue role_wait;
	usb_role current_role;
	phy_mode resource_mode;
	unsigned irq;
	irq_type irq_type;
	uint16_t pending_tx;
	uint16_t pending_rx;
	uint8_t pending_usb;
	uint16_t pending_gadget_tx;
	uint16_t pending_gadget_rx;
	uint8_t pending_gadget_usb;
	uint64_t gadget_generation;
	uint64_t pending_gadget_generation;
	irq_thread*irq_thread;
	bool irq_registered;
	bool resources_ready;
	bool dynamic_role;
	bool monitor_role;
	bool role_stopping;
	bool removing;
	bool role_dirty;
	bool supports_host;
	bool supports_device;
	bool sram_claimed;
	uint8_t*sram_control;
	uintn_t sram_mapping;
	size_t sram_mapping_size;
	uint32_t sram_saved;

	usb_hcd hcd;
	bool hcd_registered;
	bool host_running;
	bool port_connected;
	bool port_change;

	usb_gadget gadget;
	sunxi_musb_ep ep0;
	sunxi_musb_ep gadget_eps[SUNXI_MUSB_MAX_GADGET_EPS];
	unsigned gadget_ep_count;
	sunxi_musb_ep0_state ep0_state;
	usb_ctrlrequest ep0_setup;
	uint8_t ep0_response[SUNXI_MUSB_EP0_FIFO_BYTES];
	size_t ep0_host_length;
	size_t ep0_transferred;
	size_t ep0_internal_length;
	unsigned ep0_generation;
	uint8_t pending_address;
	bool gadget_registered;
	bool gadget_active;
	bool gadget_started;
	bool gadget_event_blocked;
	bool pullup_wanted;
	bool ep0_internal;
	bool pending_address_valid;
	bool ep0_delayed_status;
	bool ep0_setup_pending;
	bool ep0_status_waiting;
	bool ep0_dataend_pending;
};

static inline bool sunxi_musb_gadget_generation_current(
	const sunxi_musb*musb,uint64_t generation
){
	return musb&&musb->gadget_active&&musb->gadget_generation==generation;
}

static inline sunxi_musb_request*sunxi_musb_request_from_usb(
	usb_request*request
){
	return request?container_of(request,sunxi_musb_request,request):NULL;
}

static inline sunxi_musb_ep*sunxi_musb_ep_from_usb(usb_ep*ep){
	return ep?container_of(ep,sunxi_musb_ep,ep):NULL;
}

extern uint8_t sunxi_musb_readb(sunxi_musb*musb,unsigned offset);
extern uint16_t sunxi_musb_readw(sunxi_musb*musb,unsigned offset);
extern void sunxi_musb_writeb(sunxi_musb*musb,unsigned offset,uint8_t value);
extern void sunxi_musb_writew(sunxi_musb*musb,unsigned offset,uint16_t value);
extern void sunxi_musb_select(sunxi_musb*musb,unsigned endpoint);
extern uint8_t sunxi_musb_ep_readb(sunxi_musb*musb,unsigned offset);
extern uint16_t sunxi_musb_ep_readw(sunxi_musb*musb,unsigned offset);
extern void sunxi_musb_ep_writeb(sunxi_musb*musb,unsigned offset,uint8_t value);
extern void sunxi_musb_ep_writew(sunxi_musb*musb,unsigned offset,uint16_t value);
extern void sunxi_musb_fifo_read(sunxi_musb*musb,unsigned endpoint,void*buffer,size_t length);
extern void sunxi_musb_fifo_write(sunxi_musb*musb,unsigned endpoint,const void*buffer,size_t length);
extern void sunxi_musb_flush_endpoint(sunxi_musb*musb,unsigned endpoint,bool direction_in);
extern int sunxi_musb_configure_fifos(sunxi_musb*musb);
extern int sunxi_musb_wait_irq(sunxi_musb*musb,usb_urb*urb,uint16_t tx,uint16_t rx,unsigned timeout_ms,uint8_t*bus_status);
extern void sunxi_musb_clear_pending(sunxi_musb*musb,uint16_t tx,uint16_t rx,uint8_t usb);

extern int sunxi_musb_gadget_register(sunxi_musb*musb);
extern int sunxi_musb_gadget_unregister(sunxi_musb*musb);
extern int sunxi_musb_gadget_activate(sunxi_musb*musb);
extern int sunxi_musb_gadget_deactivate(sunxi_musb*musb,int status);
extern void sunxi_musb_gadget_interrupt(
	sunxi_musb*musb,uint8_t intrusb,uint16_t intrtx,uint16_t intrrx,
	uint64_t generation
);

extern int sunxi_musb_host_activate(sunxi_musb*musb);
extern int sunxi_musb_host_deactivate(sunxi_musb*musb);
extern void sunxi_musb_host_interrupt(sunxi_musb*musb,uint8_t intrusb,uint16_t intrtx,uint16_t intrrx);

extern int sunxi_usb2_phy_set_squelch(phy*generic,bool enabled);
extern int sunxi_usb2_phy_detect_mode(phy*generic,phy_mode*mode,bool*vbus);

#endif
