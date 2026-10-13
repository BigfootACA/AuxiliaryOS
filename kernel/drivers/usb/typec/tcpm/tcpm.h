/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef KERNEL_DRIVERS_USB_TYPEC_TCPM_TCPM_H
#define KERNEL_DRIVERS_USB_TYPEC_TCPM_TCPM_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/time/timer.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/usb/usb.h>
#include<kernel/usb/typec.h>
#include<kernel/usb/tcpm.h>

#define TCPM_RX_DEPTH 16U
#define TCPM_EVENT_CC       BIT(0)
#define TCPM_EVENT_VBUS     BIT(1)
#define TCPM_EVENT_TX       BIT(2)
#define TCPM_EVENT_HARD_RST BIT(3)
#define TCPM_EVENT_TCPC_RST BIT(4)
#define TCPM_EVENT_ERROR    BIT(5)
#define TCPM_EVENT_REQUEST  BIT(6)

typedef enum tcpm_state{
	TCPM_UNATTACHED,
	TCPM_TRY_SOURCE,
	TCPM_TRY_SINK,
	TCPM_TOGGLING,
	TCPM_SRC_STARTUP,
	TCPM_SRC_SEND_CAP,
	TCPM_SRC_WAIT_REQUEST,
	TCPM_SRC_SEND_ACCEPT,
	TCPM_SRC_TRANSITION,
	TCPM_SRC_READY,
	TCPM_SNK_STARTUP,
	TCPM_SNK_WAIT_CAP,
	TCPM_SNK_GET_CAP,
	TCPM_SNK_SEND_REQUEST,
	TCPM_SNK_WAIT_ACCEPT,
	TCPM_SNK_WAIT_PSRDY,
	TCPM_SNK_READY,
	TCPM_SOFT_RESET_SEND,
	TCPM_SOFT_RESET_WAIT,
	TCPM_SOFT_RESET_ACCEPT,
	TCPM_HARD_RESET_SEND,
	TCPM_HARD_RESET_BEGIN,
	TCPM_HARD_RESET_SOURCE_ON,
	TCPM_HARD_RESET_SINK_ON,
	TCPM_DR_SWAP_SEND,
	TCPM_DR_SWAP_WAIT,
	TCPM_DR_SWAP_ACCEPT,
	TCPM_DR_SWAP_CHANGE,
	TCPM_PR_SWAP_SEND,
	TCPM_PR_SWAP_WAIT,
	TCPM_PR_SWAP_ACCEPT,
	TCPM_PR_SWAP_START,
	TCPM_PR_SWAP_SRC_OFF,
	TCPM_PR_SWAP_SRC_WAIT_ON,
	TCPM_PR_SWAP_SNK_WAIT_OFF,
	TCPM_PR_SWAP_SNK_ON,
	TCPM_PR_SWAP_SNK_PSRDY,
	TCPM_VCONN_SWAP_SEND,
	TCPM_VCONN_SWAP_WAIT,
	TCPM_VCONN_SWAP_ACCEPT,
	TCPM_VCONN_SWAP_START,
	TCPM_VCONN_SWAP_WAIT_PSRDY,
	TCPM_BIST,
	TCPM_ERROR_RECOVERY,
	TCPM_ERROR_RECOVERY_WAIT,
}tcpm_state;

typedef enum tcpm_data_policy{
	TCPM_DATA_DUAL,
	TCPM_DATA_HOST,
	TCPM_DATA_DEVICE,
}tcpm_data_policy;

typedef struct tcpm_rx_event{
	pd_message message;
	tcpm_transmit_type sop;
}tcpm_rx_event;

struct tcpm_port{
	device*dev;
	tcpc_dev*tcpc;
	of_node connector;
	device connector_dev;
	usb_role_switch*role_provider;
	usb_role_switch*dwc3_role;
	typec_switch*orientation_switch;
	typec_mux*mux;
	typec_retimer*retimer;
	task*worker;
	wait_queue wait;
	mutex lock;
	spinlock event_lock;
	tcpm_rx_event rx[TCPM_RX_DEPTH];
	unsigned rx_head;
	unsigned rx_tail;
	unsigned rx_count;
	uint32_t events;
	tcpm_transmit_status tx_status;
	tcpm_state state;
	tcpm_state timeout_state;
	tcpm_state tx_success_state;
	tcpm_state tx_fail_state;
	uint64_t state_deadline;
	uint64_t tx_deadline;
	uint64_t attach_deadline;
	uint64_t detach_deadline;
	uint64_t role_retry_deadline;
	unsigned tx_success_delay;
	pd_message tx_message;
	tcpm_transmit_type tx_type;
	unsigned tx_retries;
	bool tx_pending;
	bool state_dirty;
	bool stopping;
	bool worker_started;
	typec_port_type port_type;
	tcpm_data_policy data_policy;
	typec_role try_role;
	typec_role pwr_role;
	typec_role vconn_role;
	typec_data_role data_role;
	typec_cc_status cc1;
	typec_cc_status cc2;
	typec_cc_status source_rp;
	typec_cc_polarity polarity;
	uint32_t src_pdo[PDO_MAX_OBJECTS];
	uint32_t snk_pdo[PDO_MAX_OBJECTS];
	uint32_t partner_src[PDO_MAX_OBJECTS];
	uint32_t partner_snk[PDO_MAX_OBJECTS];
	unsigned nr_src_pdo;
	unsigned nr_snk_pdo;
	unsigned nr_partner_src;
	unsigned nr_partner_snk;
	unsigned operating_snk_mw;
	unsigned max_rev;
	unsigned negotiated_rev;
	uint8_t pd_revision[4];
	unsigned message_id;
	unsigned hard_reset_count;
	unsigned caps_count;
	unsigned soft_reset_count;
	int rx_msgid[5];
	uint32_t sink_request;
	uint32_t bist_request;
	unsigned req_mv;
	unsigned req_ma;
	unsigned req_mw;
	int requested_data;
	int requested_power;
	int requested_vconn;
	usb_role reported_role;
	typec_orientation orientation;
	bool attached;
	bool connected;
	bool vbus_present;
	bool vbus_source;
	bool vconn_source;
	bool pd_rx;
	bool explicit_contract;
	bool pd_capable;
	bool toggling;
	bool try_role_valid;
	bool request_none;
	bool connector_child;
	bool pd_supported;
};

extern uint64_t tcpm_now(void);
extern bool tcpm_prop_present(const of_node*node,const char*name);
extern bool tcpm_is_rp(typec_cc_status cc);
extern bool tcpm_is_rd(typec_cc_status cc);
extern tcpm_state tcpm_ready_state(const tcpm_port*port);
extern void tcpm_wake(tcpm_port*port,uint32_t events);
extern void tcpm_set_state(tcpm_port*port,tcpm_state state);
extern void tcpm_set_state_delayed(tcpm_port*port,tcpm_state state,unsigned delay,tcpm_state timeout);
extern void tcpm_reset_ids(tcpm_port*port);
extern int tcpm_tcpc_set_vbus(tcpm_port*port,bool on,bool charge);
extern int tcpm_tcpc_set_vconn(tcpm_port*port,bool on);
extern int tcpm_tcpc_set_pd_rx(tcpm_port*port,bool on);
extern int tcpm_set_path(tcpm_port*port);
extern int tcpm_set_roles(tcpm_port*port,bool attached,typec_role power,typec_data_role data);
extern typec_data_role tcpm_sink_data_role(const tcpm_port*port);
extern typec_cc_status tcpm_rp_from_pdo(uint32_t pdo);
extern int tcpm_apply_role(tcpm_port*port);
extern int tcpm_send(
	tcpm_port*port,
	tcpm_transmit_type sop,
	const pd_message*message,
	tcpm_state success,
	unsigned success_delay,
	tcpm_state failure
);
extern int tcpm_send_control(tcpm_port*port,pd_ctrl_msg_type type,tcpm_state success,unsigned success_delay,tcpm_state failure);
extern int tcpm_send_data(
	tcpm_port*port,
	pd_data_msg_type type,
	const uint32_t*payload,
	unsigned count,
	tcpm_state success,
	unsigned success_delay,
	tcpm_state failure
);
extern void tcpm_tx_failed(tcpm_port*port);
extern void tcpm_process_tx(tcpm_port*port,tcpm_transmit_status status);
extern void tcpm_detach(tcpm_port*port);
extern int tcpm_begin_unattached(tcpm_port*port);
extern bool tcpm_source_candidate(const tcpm_port*port);
extern bool tcpm_sink_candidate(const tcpm_port*port);
extern bool tcpm_disconnected(const tcpm_port*port);
extern int tcpm_attach_source(tcpm_port*port);

extern int tcpm_attach_sink(tcpm_port*port);
extern void tcpm_refresh_cc(tcpm_port*port);
extern void tcpm_refresh_vbus(tcpm_port*port);
extern void tcpm_connection_changed(tcpm_port*port);
extern int tcpm_validate_pdos(const uint32_t*pdos,unsigned count,bool source);
extern void tcpm_handle_message(tcpm_port*port,const tcpm_rx_event*event);
extern bool tcpm_pop_rx(tcpm_port*port,tcpm_rx_event*out);
extern void tcpm_flush_rx(tcpm_port*port);
extern void tcpm_handle_requests(tcpm_port*port);
extern int tcpm_worker(void*argument);

#endif
