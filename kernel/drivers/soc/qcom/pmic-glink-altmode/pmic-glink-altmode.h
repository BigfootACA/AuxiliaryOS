/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_SOC_QCOM_PMIC_GLINK_ALTMODE_PMIC_GLINK_ALTMODE_H
#define KERNEL_DRIVERS_SOC_QCOM_PMIC_GLINK_ALTMODE_PMIC_GLINK_ALTMODE_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/usb/typec.h>
#include <kernel/interaction/display/display-dp-events.h>
#include<kernel/soc/qcom/pmic-glink.h>

#define PMIC_GLINK_MAX_EVENTS      64U
#define PMIC_GLINK_REQUEST_TIMEOUT 5000U
#define PMIC_GLINK_DRAIN_TIMEOUT 5000U
#define PMIC_GLINK_RETRY_DELAY 250U
#define PMIC_GLINK_MAX_RETRIES 3U

#define USBC_SC8180X_NOTIFY_IND 0x13U
#define USBC_CMD_WRITE_REQ      0x15U
#define USBC_NOTIFY_IND         0x16U

#define ALTMODE_PAN_EN  0x10U
#define ALTMODE_PAN_ACK 0x11U

#define MUX_CTRL_STATE_NO_CONN    0U
#define MUX_CTRL_STATE_USB3_ONLY  1U
#define MUX_CTRL_STATE_DP4LN      2U
#define MUX_CTRL_STATE_USB3_DP    3U
#define MUX_CTRL_STATE_TUNNELING  4U

#define SC8180X_PORT_MASK        UINT32_C(0x000000ff)
#define SC8180X_ORIENTATION_MASK UINT32_C(0x0000ff00)
#define SC8180X_MUX_MASK         UINT32_C(0x00ff0000)
#define SC8180X_MODE_MASK        UINT32_C(0x3f000000)
#define SC8180X_HPD_STATE_MASK   UINT32_C(0x40000000)
#define SC8180X_HPD_IRQ_MASK     UINT32_C(0x80000000)

#define SC8280XP_DPAM_MASK      0x3fU
#define SC8280XP_HPD_STATE_MASK BIT(6)
#define SC8280XP_HPD_IRQ_MASK   BIT(7)
#define SC8280XP_USB_SPEED_MASK 0x07U
#define SC8280XP_CABLE_TYPE_MASK 0x38U
#define SC8280XP_CABLE_TYPE_SHIFT 3U
#define SC8280XP_ROUNDED_CABLE_MASK BIT(6)
#define SC8280XP_POWER_LIMITED_MASK BIT(7)

typedef enum pmic_altmode_event_type{
	PMIC_ALTMODE_EVENT_STATE,
	PMIC_ALTMODE_EVENT_NOTIFY,
}pmic_altmode_event_type;

typedef struct pmic_altmode_event{
	list node;
	pmic_altmode_event_type type;
	bool online;
	unsigned port;
	typec_orientation orientation;
	uint16_t svid;
	uint8_t mux_ctrl;
	uint8_t mode;
	bool mode_valid;
	bool hpd_state;
	bool hpd_irq;
	uint8_t usb_speed;
	uint8_t cable_type;
	bool rounded_cable;
	bool power_limited;
	uint64_t generation;
}pmic_altmode_event;

typedef struct pmic_glink_altmode_port {
	of_node node;
	typec_switch *typec_switch;
	typec_mux *typec_mux;
	typec_retimer *typec_retimer;
	display_dp_event_source *dp_events;
	typec_orientation orientation;
	uint16_t svid;
	unsigned long mode;
	typec_orientation reported_orientation;
	pmic_altmode_event retry;
	unsigned int retry_count;
	unsigned int index;
	bool active;
	bool state_valid;
	bool retry_pending;
} pmic_glink_altmode_port;

struct qcom_pmic_glink_altmode{
	device*dev;
	qcom_pmic_glink*glink;
	qcom_pmic_glink_client*client;
	uint32_t owner;
	pmic_glink_altmode_port ports[PMIC_GLINK_MAX_PORTS];
	spinlock state_lock;
	spinlock event_lock;
	mutex request_lock;
	completion event_available;
	completion request_ack;
	list_queue events;
	pmic_altmode_event*pending_state;
	task*worker;
	uint64_t generation;
	unsigned traced_notifications;
	bool online;
	bool notifications_requested;
	bool stopping;
	bool resync;
};

typedef struct usbc_write_request{
	qcom_pmic_glink_header header;
	uint32_t command;
	uint32_t argument;
	uint32_t reserved;
}cdecl_attr_packed usbc_write_request;

typedef struct usbc_sc8180x_notify{
	qcom_pmic_glink_header header;
	uint32_t notification;
	uint32_t reserved[2];
}cdecl_attr_packed usbc_sc8180x_notify;

typedef struct usbc_notify{
	qcom_pmic_glink_header header;
	uint8_t port;
	uint8_t orientation;
	uint8_t mux_ctrl;
	uint8_t reserved;
	uint16_t vid;
	uint16_t svid;
	uint8_t extended[12];
}cdecl_attr_packed usbc_notify;

extern bool pmic_altmode_stamp_event(qcom_pmic_glink_altmode*altmode,pmic_altmode_event*event);
extern int pmic_altmode_queue(qcom_pmic_glink_altmode*altmode,const pmic_altmode_event*event);
extern pmic_altmode_event*pmic_altmode_dequeue(qcom_pmic_glink_altmode*altmode);
extern int pmic_altmode_set_safe(pmic_glink_altmode_port*port);
extern int pmic_altmode_configure_port(qcom_pmic_glink_altmode *altmode,
				       pmic_glink_altmode_port *port,
				       const typec_mux_state *state,
				       typec_orientation orientation,
				       uint64_t generation);
extern int pmic_altmode_worker(void*argument);
extern int pmic_altmode_get_route(device*dev,pmic_glink_altmode_port*port);
extern typec_orientation pmic_altmode_orientation(uint8_t orientation);
extern void pmic_altmode_sc8180x_notify(qcom_pmic_glink_altmode*altmode,const void*data,size_t length);
extern void pmic_altmode_sc8280xp_notify(qcom_pmic_glink_altmode*altmode,uint16_t svid,const void*data,size_t length);

#endif
