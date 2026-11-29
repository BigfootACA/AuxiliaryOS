/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm PMIC GLINK client interface, derived from Linux pmic_glink.h. */

#ifndef INCLUDE_KERNEL_SOC_QCOM_PMIC_GLINK_H
#define INCLUDE_KERNEL_SOC_QCOM_PMIC_GLINK_H

#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

typedef struct device device;
typedef union of_node of_node;
typedef struct typec_switch typec_switch;
typedef struct qcom_pmic_glink qcom_pmic_glink;
typedef struct qcom_pmic_glink_client qcom_pmic_glink_client;
typedef struct qcom_pmic_glink_altmode qcom_pmic_glink_altmode;
typedef struct qcom_pmic_glink_ucsi qcom_pmic_glink_ucsi;
typedef struct qcom_pmic_glink_mca qcom_pmic_glink_mca;
typedef struct qcom_pmic_glink_battmgr qcom_pmic_glink_battmgr;

#define PMIC_GLINK_OWNER_BATTMGR  32778U
#define PMIC_GLINK_OWNER_USBC     32779U
#define PMIC_GLINK_OWNER_USBC_PAN 32780U

#define PMIC_GLINK_REQ_RESP 1U
#define PMIC_GLINK_NOTIFY   2U

typedef struct qcom_pmic_glink_header{
	uint32_t owner;
	uint32_t type;
	uint32_t opcode;
}cdecl_attr_packed qcom_pmic_glink_header;

typedef void(*qcom_pmic_glink_rx_callback)(const void*data,size_t length,void*private);
typedef void(*qcom_pmic_glink_state_callback)(bool online,void*private);

header_func uint32_t qcom_pmic_glink_cpu_to_le32(uint32_t value){
	#if __BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
	#else
	return value;
	#endif
}

header_func uint32_t qcom_pmic_glink_le32_to_cpu(uint32_t value){
	return qcom_pmic_glink_cpu_to_le32(value);
}

extern qcom_pmic_glink_client*qcom_pmic_glink_client_register(
	qcom_pmic_glink*glink,uint32_t owner,qcom_pmic_glink_rx_callback receive,
	qcom_pmic_glink_state_callback state,void*private
);
extern int qcom_pmic_glink_client_unregister(qcom_pmic_glink_client*client);
extern int qcom_pmic_glink_send(qcom_pmic_glink_client*client,const void*data,size_t length);

#define PMIC_GLINK_MAX_PORTS 3U
extern int pmic_glink_parse_ports(device*dev,of_node*ports);
extern bool pmic_glink_legacy_usb(const of_node*connector,of_node*usb);
extern typec_switch*pmic_glink_get_switch(device*dev,const of_node*connector);

extern qcom_pmic_glink_altmode*qcom_pmic_glink_altmode_register(qcom_pmic_glink*glink,device*dev);
extern int qcom_pmic_glink_altmode_unregister(qcom_pmic_glink_altmode*altmode);

extern qcom_pmic_glink_ucsi*qcom_pmic_glink_ucsi_register(qcom_pmic_glink*glink,device*dev);
extern int qcom_pmic_glink_ucsi_unregister(qcom_pmic_glink_ucsi*ucsi);

extern qcom_pmic_glink_mca*qcom_pmic_glink_mca_register(qcom_pmic_glink*glink,device*dev);
extern int qcom_pmic_glink_mca_unregister(qcom_pmic_glink_mca*mca);
/* Ask the MCA charger to power VBUS for an accessory; ENODEV without one. */
extern int qcom_pmic_glink_mca_set_reverse_supply(bool enable);

extern qcom_pmic_glink_battmgr*qcom_pmic_glink_battmgr_register(qcom_pmic_glink*glink,device*dev);
extern int qcom_pmic_glink_battmgr_unregister(qcom_pmic_glink_battmgr*battmgr);

#endif
