/* SPDX-License-Identifier: ISC */
/* Copyright (c) 2018 The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include<stdlib.h>
#include"snoc.h"

struct pipe_cfg{uint32_t pipe,direction,entries,bytes,flags;};
struct service_cfg{uint32_t service,direction,pipe;};
struct wlan_cfg{
	uint32_t n_pipe;
	struct pipe_cfg pipes[12];
	uint32_t n_service;
	struct service_cfg services[24];
};

#define FIELD(_s,_f) {QMI_UNSIGNED_4_BYTE,1,4,NO_ARRAY,0,offsetof(struct _s,_f),NULL}
#define END {.data_type=QMI_EOTI}
static const qmi_elem_info pipe_ei[]={
	FIELD(pipe_cfg,pipe),FIELD(pipe_cfg,direction),FIELD(pipe_cfg,entries),FIELD(pipe_cfg,bytes),FIELD(pipe_cfg,flags),END,
};
static const qmi_elem_info service_ei[]={
	FIELD(service_cfg,service),FIELD(service_cfg,direction),FIELD(service_cfg,pipe),END,
};
static const qmi_elem_info cfg_ei[]={
	{QMI_DATA_LEN,1,1,NO_ARRAY,0x11,offsetof(struct wlan_cfg,n_pipe),NULL},
	{QMI_STRUCT,12,sizeof(struct pipe_cfg),VAR_LEN_ARRAY,0x11,offsetof(struct wlan_cfg,pipes),pipe_ei},
	{QMI_DATA_LEN,1,1,NO_ARRAY,0x12,offsetof(struct wlan_cfg,n_service),NULL},
	{QMI_STRUCT,24,sizeof(struct service_cfg),VAR_LEN_ARRAY,0x12,offsetof(struct wlan_cfg,services),service_ei},END,
};

int ath10k_snoc_configure(ath10k_snoc*s){
	struct wlan_cfg req={.n_pipe=12,.pipes={
		{0,2,32,2048,0},{1,1,32,2048,0},{2,1,64,2048,0},{3,2,32,2048,0},
		{4,2,256,256,8},{5,2,1024,64,8},{6,3,32,16384,0},{7,4,0,0,8},
		{8,1,32,2048,0},{9,1,32,2048,0},{10,1,32,2048,0},{11,1,32,2048,0},
	}};
	for(unsigned i=0;i<5;i++){
		req.services[req.n_service++]=(struct service_cfg){0x100+i,2,3};
		req.services[req.n_service++]=(struct service_cfg){0x100+i,1,2};
	}
	req.services[req.n_service++]=(struct service_cfg){1,2,0};
	req.services[req.n_service++]=(struct service_cfg){1,1,2};
	req.services[req.n_service++]=(struct service_cfg){0x300,2,4};
	req.services[req.n_service++]=(struct service_cfg){0x300,1,1};
	req.services[req.n_service++]=(struct service_cfg){0x301,1,9};
	req.services[req.n_service++]=(struct service_cfg){0x302,1,10};
	req.services[req.n_service++]=(struct service_cfg){0x600,1,11};
	s->response=(qmi_response_type_v01){0};
	return ath_wlfw_send(s->qmi,&s->txn,0x23,1024,cfg_ei,&req,ath_wlfw_response_ei,&s->response);
}
