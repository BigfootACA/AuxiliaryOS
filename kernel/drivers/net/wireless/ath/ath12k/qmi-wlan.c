/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) 2018-2021 The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include"transport-internal.h"

struct wlan_config{
	char version[17];
	uint32_t num_target,num_services;
	struct ath12k_ce_target target[12];
	struct ath12k_ce_service services[24];
};

#define FIELD(_type,_size,_tlv,_struct,_member) \
	{_type,1,_size,NO_ARRAY,_tlv,offsetof(struct _struct,_member),NULL}
#define U32(_struct,_member) FIELD(QMI_UNSIGNED_4_BYTE,4,0,_struct,_member)
#define END {.data_type=QMI_EOTI}

static const qmi_elem_info target_ei[]={
	U32(ath12k_ce_target,pipe),U32(ath12k_ce_target,direction),
	U32(ath12k_ce_target,entries),U32(ath12k_ce_target,bytes),U32(ath12k_ce_target,flags),END,
};

static const qmi_elem_info service_ei[]={
	U32(ath12k_ce_service,service),U32(ath12k_ce_service,direction),U32(ath12k_ce_service,pipe),END,
};

static const qmi_elem_info config_ei[]={
	{QMI_STRING,17,1,NO_ARRAY,0x10,offsetof(struct wlan_config,version),NULL},
	FIELD(QMI_DATA_LEN,1,0x11,wlan_config,num_target),
	{QMI_STRUCT,12,sizeof(struct ath12k_ce_target),VAR_LEN_ARRAY,0x11,
	 offsetof(struct wlan_config,target),target_ei},
	FIELD(QMI_DATA_LEN,1,0x12,wlan_config,num_services),
	{QMI_STRUCT,24,sizeof(struct ath12k_ce_service),VAR_LEN_ARRAY,0x12,
	 offsetof(struct wlan_config,services),service_ei},END,
};

static const qmi_elem_info response_ei[]={
	{QMI_STRUCT,1,sizeof(qmi_response_type_v01),NO_ARRAY,2,0,qmi_response_type_v01_ei},END,
};

int ath12k_qmi_wlan_config(struct ath12k_qmi*qmi,const struct ath12k_ce_config*config){
	struct wlan_config req={.version="AuxiliaryOS"};
	if(!qmi||!config||!config->target||!config->services||!config->num_target||
		config->num_target>ARRAY_SIZE(req.target)||!config->num_services||
		config->num_services>ARRAY_SIZE(req.services))return EINVAL;
	req.num_target=config->num_target,req.num_services=config->num_services;
	memcpy(req.target,config->target,req.num_target*sizeof(req.target[0]));
	memcpy(req.services,config->services,req.num_services*sizeof(req.services[0]));
	return ath12k_qmi_send(qmi,0x23,803,config_ei,&req,response_ei,&qmi->response);
}

int ath12k_qmi_wlan_ini(struct ath12k_qmi*qmi){
	static const qmi_elem_info ei[]={
		{QMI_UNSIGNED_1_BYTE,1,1,NO_ARRAY,0x10,0,NULL},END,
	};
	uint8_t logging=1;
	return ath12k_qmi_send(qmi,0x2f,7,ei,&logging,response_ei,&qmi->response);
}

int ath12k_qmi_wlan_mode(struct ath12k_qmi*qmi){
	static const qmi_elem_info ei[]={
		{QMI_UNSIGNED_4_BYTE,1,4,NO_ARRAY,1,0,NULL},END,
	};
	uint32_t mode=0;
	return ath12k_qmi_send(qmi,0x22,11,ei,&mode,response_ei,&qmi->response);
}
