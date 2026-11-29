/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_SOC_QCOM_PMIC_GLINK_UCSI_H
#define KERNEL_DRIVERS_SOC_QCOM_PMIC_GLINK_UCSI_H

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
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/time/timer.h>
#include<kernel/core/driver.h>
#include<kernel/connections/gpio.h>
#include<kernel/usb/usb.h>
#include<kernel/usb/typec.h>
#include<kernel/soc/qcom/pmic-glink.h>

#define PMIC_GLINK_UCSI_TIMEOUT_MS 5000U
#define PMIC_GLINK_UCSI_POLL_MS    2U
#define PMIC_GLINK_UCSI_ROUTE_RETRY_MS 250U
#define PMIC_GLINK_UCSI_INITIAL_RETRIES 3U
#define PMIC_GLINK_UCSI_LEGACY_POLL_MS 1000U
#define UCSI_CONNECTOR_STATUS_SIZE 19U

#define UC_UCSI_READ_BUF_REQ    0x11U
#define UC_UCSI_WRITE_BUF_REQ   0x12U
#define UC_UCSI_USBC_NOTIFY_IND 0x13U

#define UCSI_VERSION_OFFSET     0U
#define UCSI_CCI_OFFSET         4U
#define UCSI_CONTROL_OFFSET     8U
#define UCSI_MESSAGE_IN_OFFSET 16U
#define UCSI_MESSAGE_OUT_V1    32U
#define UCSI_MESSAGE_OUT_V2   272U
#define UCSI_BUFFER_V1_SIZE    (UCSI_MESSAGE_OUT_V1*2U-UCSI_MESSAGE_IN_OFFSET)
#define UCSI_BUFFER_V2_SIZE    (UCSI_MESSAGE_OUT_V2*2U-UCSI_MESSAGE_IN_OFFSET)
#define UCSI_VERSION_1_0     0x0100U
#define UCSI_VERSION_2_0     0x0200U

#define UCSI_CCI_CONNECTOR(value) (((value)>>1)&0x7fU)
#define UCSI_CCI_LENGTH(value)    (((value)>>8)&0xffU)
#define UCSI_CCI_NOT_SUPPORTED BIT(25)
#define UCSI_CCI_RESET_COMPLETE BIT(27)
#define UCSI_CCI_BUSY BIT(28)
#define UCSI_CCI_ACK_COMPLETE BIT(29)
#define UCSI_CCI_ERROR BIT(30)
#define UCSI_CCI_COMMAND_COMPLETE BIT(31)

#define UCSI_PPM_RESET                 0x01U
#define UCSI_ACK_CC_CI                 0x04U
#define UCSI_SET_NOTIFICATION_ENABLE   0x05U
#define UCSI_GET_CONNECTOR_STATUS      0x12U
#define UCSI_CONNECTOR_NUMBER(number) ((uint64_t)(number)<<16)
#define UCSI_ACK_CONNECTOR_CHANGE      BIT(16)
#define UCSI_ACK_COMMAND_COMPLETE      BIT(17)
#define UCSI_ENABLE_NTFY_CMD_COMPLETE      BIT(16)
#define UCSI_ENABLE_NTFY_PARTNER_CHANGE    BIT(27)
#define UCSI_ENABLE_NTFY_PWR_DIR_CHANGE    BIT(28)
#define UCSI_ENABLE_NTFY_CONNECTOR_CHANGE  BIT(30)
#define UCSI_ENABLE_NTFY_ERROR             BIT(31)

#define UCSI_STATUS_CONNECTED      BIT(19)
#define UCSI_STATUS_PARTNER_USB    BIT(21)
#define UCSI_STATUS_PARTNER_SHIFT  29U
#define UCSI_STATUS_PARTNER_MASK   0x7U
#define UCSI_PARTNER_DFP           1U
#define UCSI_PARTNER_UFP           2U
#define UCSI_PARTNER_CABLE_UFP     4U

typedef struct pmic_glink_ucsi_port{
	of_node node;
	device consumer;
	gpio_desc*orientation_gpio;
	typec_switch*orientation_switch;
	usb_role_switch*role_switch;
	typec_orientation orientation;
	typec_orientation logged_orientation;
	const char*logged_source;
	usb_role role;
	uint8_t status[UCSI_CONNECTOR_STATUS_SIZE];
	unsigned index;
	size_t status_length;
	bool routed;
	bool routed_connected;
	bool active;
	bool prime_orientation;
	bool retry_route;
	bool use_role_switch;
}pmic_glink_ucsi_port;

typedef struct ucsi_read_request{
	qcom_pmic_glink_header header;
}cdecl_attr_packed ucsi_read_request;

typedef struct ucsi_write_request{
	qcom_pmic_glink_header header;
	uint8_t buffer[UCSI_BUFFER_V2_SIZE];
	uint32_t reserved;
}cdecl_attr_packed ucsi_write_request;

typedef struct ucsi_write_response{
	qcom_pmic_glink_header header;
	uint32_t return_code;
}cdecl_attr_packed ucsi_write_response;

typedef struct ucsi_notify_indication{
	qcom_pmic_glink_header header;
	uint32_t notification;
	uint32_t receiver;
	uint32_t reserved;
}cdecl_attr_packed ucsi_notify_indication;

struct qcom_pmic_glink_ucsi{
	device*dev;
	qcom_pmic_glink*glink;
	qcom_pmic_glink_client*client;
	pmic_glink_ucsi_port ports[PMIC_GLINK_MAX_PORTS];
	uint8_t read_buffer[UCSI_BUFFER_V2_SIZE];
	size_t read_length;
	uint16_t version;
	int read_result;
	int write_result;
	completion read_ack;
	completion write_ack;
	completion event;
	spinlock state_lock;
	task*worker;
	uint64_t generation;
	uint64_t initialized_generation;
	uint64_t scan_at;
	unsigned initial_retries;
	unsigned notify_connector;
	bool online;
	bool notify_pending;
	bool legacy_poll;
	bool stopping;
};

extern int pmic_ucsi_worker(void*argument);
extern void pmic_ucsi_receive(const void*data,size_t length,void*private);
extern void pmic_ucsi_state_change(bool online,void*private);
extern void pmic_ucsi_disconnect_all(qcom_pmic_glink_ucsi*ucsi);
extern void pmic_ucsi_put_ports(qcom_pmic_glink_ucsi*ucsi);
extern bool pmic_ucsi_node_seen(const of_node*nodes,unsigned count,const of_node*node);
extern int pmic_ucsi_parse_ports(qcom_pmic_glink_ucsi*ucsi);
extern int pmic_ucsi_update_status(qcom_pmic_glink_ucsi*ucsi,unsigned index,const uint8_t*status);
extern int pmic_ucsi_get_orientation_gpio(qcom_pmic_glink_ucsi*ucsi,pmic_glink_ucsi_port*port);
extern int pmic_ucsi_get_role_switch(pmic_glink_ucsi_port*port);

#endif
