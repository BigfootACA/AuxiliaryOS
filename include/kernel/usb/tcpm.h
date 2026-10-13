/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Reusable USB Type-C Port Manager / USB Power Delivery interface. */

#ifndef _KERNEL_TCPM_H
#define _KERNEL_TCPM_H

#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/usb/pd.h>

struct device;
typedef struct tcpc_dev tcpc_dev;
typedef struct tcpm_port tcpm_port;

typedef enum typec_cc_status{
	TYPEC_CC_OPEN,
	TYPEC_CC_RA,
	TYPEC_CC_RD,
	TYPEC_CC_RP_DEF,
	TYPEC_CC_RP_1_5,
	TYPEC_CC_RP_3_0,
}typec_cc_status;

typedef enum typec_cc_polarity{
	TYPEC_POLARITY_CC1,
	TYPEC_POLARITY_CC2,
}typec_cc_polarity;

typedef enum typec_role{
	TYPEC_SINK,
	TYPEC_SOURCE,
}typec_role;

typedef enum typec_data_role{
	TYPEC_DEVICE,
	TYPEC_HOST,
}typec_data_role;

typedef enum typec_port_type{
	TYPEC_PORT_SRC,
	TYPEC_PORT_SNK,
	TYPEC_PORT_DRP,
}typec_port_type;

typedef enum tcpm_transmit_status{
	TCPC_TX_SUCCESS,
	TCPC_TX_DISCARDED,
	TCPC_TX_FAILED,
}tcpm_transmit_status;

typedef enum tcpm_transmit_type{
	TCPC_TX_SOP,
	TCPC_TX_SOP_PRIME,
	TCPC_TX_SOP_PRIME_PRIME,
	TCPC_TX_SOP_DEBUG_PRIME,
	TCPC_TX_SOP_DEBUG_PRIME_PRIME,
	TCPC_TX_HARD_RESET,
	TCPC_TX_CABLE_RESET,
	TCPC_TX_BIST_MODE_2,
}tcpm_transmit_type;

#define PD_T_TCPC_TX_TIMEOUT 100U

struct tcpc_dev{
	const of_node*connector;
	void*driver_data;
	/* The controller provides CC/role handling but has no USB-PD PHY. */
	bool no_pd;
	int(*init)(tcpc_dev*tcpc);
	int(*get_vbus)(tcpc_dev*tcpc);
	int(*get_current_limit)(tcpc_dev*tcpc);
	int(*set_cc)(tcpc_dev*tcpc,typec_cc_status cc);
	int(*get_cc)(tcpc_dev*tcpc,typec_cc_status*cc1,typec_cc_status*cc2);
	int(*set_polarity)(tcpc_dev*tcpc,typec_cc_polarity polarity);
	int(*set_vconn)(tcpc_dev*tcpc,bool on);
	int(*set_vbus)(tcpc_dev*tcpc,bool on,bool charge);
	int(*set_current_limit)(tcpc_dev*tcpc,uint32_t max_ma,uint32_t mv);
	/* Optional programmable source supply callback for non-fixed PDOs. */
	int(*set_supply)(tcpc_dev*tcpc,uint32_t mv,uint32_t max_ma);
	int(*set_pd_rx)(tcpc_dev*tcpc,bool on);
	int(*set_roles)(tcpc_dev*tcpc,bool attached,typec_role power,typec_data_role data);
	int(*start_toggling)(tcpc_dev*tcpc,typec_port_type port_type,typec_cc_status source_rp);
	int(*try_role)(tcpc_dev*tcpc,typec_role role);
	int(*pd_transmit)(tcpc_dev*tcpc,tcpm_transmit_type type,const pd_message*message,unsigned negotiated_rev);
};

extern tcpm_port*tcpm_register_port(struct device*dev,tcpc_dev*tcpc);
extern int tcpm_unregister_port(tcpm_port*port);
extern void tcpm_vbus_change(tcpm_port*port);
extern void tcpm_cc_change(tcpm_port*port);
extern void tcpm_pd_receive(tcpm_port*port,const pd_message*message,tcpm_transmit_type sop);
extern void tcpm_pd_transmit_complete(tcpm_port*port,tcpm_transmit_status status);
extern void tcpm_pd_hard_reset(tcpm_port*port);
extern void tcpm_tcpc_reset(tcpm_port*port);
extern void tcpm_port_error_recovery(tcpm_port*port);
extern bool tcpm_port_is_toggling(tcpm_port*port);

/* Asynchronous policy requests; completion is reflected by the role getter. */
extern int tcpm_request_data_role(tcpm_port*port,typec_data_role role);
extern int tcpm_request_power_role(tcpm_port*port,typec_role role);
extern int tcpm_request_vconn_role(tcpm_port*port,typec_role role);

#endif
