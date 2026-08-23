/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * OF-DPA control plane for standalone QEMU Rocker ports.
 */

#define TAG "rocker-ofdpa"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<netinet/in.h>
#include<kernel/core/kernel.h>
#include"rocker-private.h"

#define ROCKER_OFDPA_INTERNAL_VLAN_BASE UINT16_C(0x0f00)
#define ROCKER_OFDPA_FLOW_PRIORITY UINT32_C(1)
#define ROCKER_OFDPA_ACL_PRIORITY UINT32_C(2)
#define ROCKER_OFDPA_COMMAND_TIMEOUT_MS UINT64_C(100)

enum rocker_ofdpa_cookie_kind{
	ROCKER_OFDPA_COOKIE_INGRESS=1,
	ROCKER_OFDPA_COOKIE_VLAN,
	ROCKER_OFDPA_COOKIE_ACL,
};

typedef struct rocker_ofdpa_flow{
	uint16_t table;
	uint32_t priority;
	uint64_t cookie;
}rocker_ofdpa_flow;

static uint64_t rocker_ofdpa_cookie(
	const rocker_port*port,enum rocker_ofdpa_cookie_kind kind
){
	return ((uint64_t)port->pport<<32)|(uint64_t)kind;
}

static uint32_t rocker_ofdpa_cpu_group(const rocker_port*port){
	return ((uint32_t)port->internal_vlan<<ROCKER_GROUP_VLAN_SHIFT)&
		ROCKER_GROUP_VLAN_MASK;
}

static uint32_t rocker_ofdpa_port_group(const rocker_port*port){
	return rocker_ofdpa_cpu_group(port)|(port->pport&ROCKER_GROUP_PORT_MASK);
}

static int rocker_ofdpa_begin(
	rocker_tlv_cursor*cursor,uint16_t command,size_t*info
){
	if(rocker_tlv_put(cursor,ROCKER_TLV_CMD_TYPE,&command,sizeof(command)))
		RET(EMSGSIZE);
	*info=rocker_tlv_nest_start(cursor,ROCKER_TLV_CMD_INFO);
	return *info==SIZE_MAX?EMSGSIZE:0;
}

static int rocker_ofdpa_begin_flow(
	rocker_tlv_cursor*cursor,const rocker_ofdpa_flow*flow,size_t*info
){
	uint16_t command=ROCKER_CMD_TYPE_OF_DPA_FLOW_ADD;
	uint32_t hardtime=0;
	int r;
	if((r=rocker_ofdpa_begin(cursor,command,info)))return r;
	if(rocker_tlv_put(
		cursor,ROCKER_TLV_OF_DPA_TABLE_ID,&flow->table,sizeof(flow->table)
	))RET(EMSGSIZE);
	if(rocker_tlv_put(
		cursor,ROCKER_TLV_OF_DPA_PRIORITY,&flow->priority,sizeof(flow->priority)
	))RET(EMSGSIZE);
	if(rocker_tlv_put(
		cursor,ROCKER_TLV_OF_DPA_HARDTIME,&hardtime,sizeof(hardtime)
	))RET(EMSGSIZE);
	if(rocker_tlv_put(
		cursor,ROCKER_TLV_OF_DPA_COOKIE,&flow->cookie,sizeof(flow->cookie)
	))RET(EMSGSIZE);
	return 0;
}

static int rocker_ofdpa_prepare_ingress(
	rocker_port*port,rocker_tlv_cursor*cursor,void*arg
){
	rocker_ofdpa_flow flow={
		.table=ROCKER_OF_DPA_TABLE_ID_INGRESS_PORT,
		.priority=ROCKER_OFDPA_FLOW_PRIORITY,
		.cookie=rocker_ofdpa_cookie(port,ROCKER_OFDPA_COOKIE_INGRESS),
	};
	uint16_t next=ROCKER_OF_DPA_TABLE_ID_VLAN;
	uint32_t pport=port->pport;
	uint32_t mask=UINT32_MAX;
	size_t info;
	int r;
	(void)arg;
	if((r=rocker_ofdpa_begin_flow(cursor,&flow,&info)))return r;
	if(rocker_tlv_put(cursor,ROCKER_TLV_OF_DPA_IN_PPORT,&pport,sizeof(pport)))
		RET(EMSGSIZE);
	if(rocker_tlv_put(
		cursor,ROCKER_TLV_OF_DPA_IN_PPORT_MASK,&mask,sizeof(mask)
	))RET(EMSGSIZE);
	if(rocker_tlv_put(
		cursor,ROCKER_TLV_OF_DPA_GOTO_TABLE_ID,&next,sizeof(next)
	))RET(EMSGSIZE);
	return rocker_tlv_nest_end(cursor,info);
}

static int rocker_ofdpa_prepare_vlan(
	rocker_port*port,rocker_tlv_cursor*cursor,void*arg
){
	rocker_ofdpa_flow flow={
		.table=ROCKER_OF_DPA_TABLE_ID_VLAN,
		.priority=ROCKER_OFDPA_FLOW_PRIORITY,
		.cookie=rocker_ofdpa_cookie(port,ROCKER_OFDPA_COOKIE_VLAN),
	};
	uint16_t next=ROCKER_OF_DPA_TABLE_ID_TERMINATION_MAC;
	uint16_t vlan=0;
	uint16_t mask=htons(UINT16_MAX);
	uint16_t internal=htons(port->internal_vlan);
	uint32_t pport=port->pport;
	size_t info;
	int r;
	(void)arg;
	if((r=rocker_ofdpa_begin_flow(cursor,&flow,&info)))return r;
	if(rocker_tlv_put(cursor,ROCKER_TLV_OF_DPA_IN_PPORT,&pport,sizeof(pport)))
		RET(EMSGSIZE);
	if(rocker_tlv_put(cursor,ROCKER_TLV_OF_DPA_VLAN_ID,&vlan,sizeof(vlan)))
		RET(EMSGSIZE);
	if(rocker_tlv_put(
		cursor,ROCKER_TLV_OF_DPA_VLAN_ID_MASK,&mask,sizeof(mask)
	))RET(EMSGSIZE);
	if(rocker_tlv_put(
		cursor,ROCKER_TLV_OF_DPA_GOTO_TABLE_ID,&next,sizeof(next)
	))RET(EMSGSIZE);
	if(rocker_tlv_put(
		cursor,ROCKER_TLV_OF_DPA_NEW_VLAN_ID,&internal,sizeof(internal)
	))RET(EMSGSIZE);
	return rocker_tlv_nest_end(cursor,info);
}

static int rocker_ofdpa_prepare_acl(
	rocker_port*port,rocker_tlv_cursor*cursor,void*arg
){
	rocker_ofdpa_flow flow={
		.table=ROCKER_OF_DPA_TABLE_ID_ACL_POLICY,
		.priority=ROCKER_OFDPA_ACL_PRIORITY,
		.cookie=rocker_ofdpa_cookie(port,ROCKER_OFDPA_COOKIE_ACL),
	};
	uint16_t ethertype=0;
	uint16_t vlan=htons(port->internal_vlan);
	uint16_t vlan_mask=htons(UINT16_MAX);
	uint32_t pport=port->pport;
	uint32_t pport_mask=UINT32_MAX;
	uint32_t group=rocker_ofdpa_cpu_group(port);
	size_t info;
	int r;
	(void)arg;
	if((r=rocker_ofdpa_begin_flow(cursor,&flow,&info)))return r;
	if(rocker_tlv_put(cursor,ROCKER_TLV_OF_DPA_IN_PPORT,&pport,sizeof(pport)))
		RET(EMSGSIZE);
	if(rocker_tlv_put(
		cursor,ROCKER_TLV_OF_DPA_IN_PPORT_MASK,&pport_mask,sizeof(pport_mask)
	))RET(EMSGSIZE);
	if(rocker_tlv_put(
		cursor,ROCKER_TLV_OF_DPA_ETHERTYPE,&ethertype,sizeof(ethertype)
	))RET(EMSGSIZE);
	if(rocker_tlv_put(cursor,ROCKER_TLV_OF_DPA_VLAN_ID,&vlan,sizeof(vlan)))
		RET(EMSGSIZE);
	if(rocker_tlv_put(
		cursor,ROCKER_TLV_OF_DPA_VLAN_ID_MASK,&vlan_mask,sizeof(vlan_mask)
	))RET(EMSGSIZE);
	if(rocker_tlv_put(cursor,ROCKER_TLV_OF_DPA_GROUP_ID,&group,sizeof(group)))
		RET(EMSGSIZE);
	return rocker_tlv_nest_end(cursor,info);
}

static int rocker_ofdpa_prepare_l2_group(
	rocker_tlv_cursor*cursor,uint32_t group,uint32_t out_pport
){
	uint16_t command=ROCKER_CMD_TYPE_OF_DPA_GROUP_ADD;
	uint8_t pop_vlan=1;
	size_t info;
	int r;
	if((r=rocker_ofdpa_begin(cursor,command,&info)))return r;
	if(rocker_tlv_put(cursor,ROCKER_TLV_OF_DPA_GROUP_ID,&group,sizeof(group)))
		RET(EMSGSIZE);
	if(rocker_tlv_put(
		cursor,ROCKER_TLV_OF_DPA_OUT_PPORT,&out_pport,sizeof(out_pport)
	))RET(EMSGSIZE);
	if(rocker_tlv_put(
		cursor,ROCKER_TLV_OF_DPA_POP_VLAN,&pop_vlan,sizeof(pop_vlan)
	))RET(EMSGSIZE);
	return rocker_tlv_nest_end(cursor,info);
}

static int rocker_ofdpa_prepare_cpu_group(
	rocker_port*port,rocker_tlv_cursor*cursor,void*arg
){
	(void)arg;
	return rocker_ofdpa_prepare_l2_group(
		cursor,rocker_ofdpa_cpu_group(port),0
	);
}

static int rocker_ofdpa_prepare_port_group(
	rocker_port*port,rocker_tlv_cursor*cursor,void*arg
){
	(void)arg;
	return rocker_ofdpa_prepare_l2_group(
		cursor,rocker_ofdpa_port_group(port),port->pport
	);
}

static int rocker_ofdpa_prepare_flow_delete(
	rocker_port*port,rocker_tlv_cursor*cursor,void*arg
){
	uint16_t command=ROCKER_CMD_TYPE_OF_DPA_FLOW_DEL;
	uint64_t cookie=*(const uint64_t*)arg;
	size_t info;
	int r;
	(void)port;
	if((r=rocker_ofdpa_begin(cursor,command,&info)))return r;
	if(rocker_tlv_put(cursor,ROCKER_TLV_OF_DPA_COOKIE,&cookie,sizeof(cookie)))
		RET(EMSGSIZE);
	return rocker_tlv_nest_end(cursor,info);
}

static int rocker_ofdpa_prepare_group_delete(
	rocker_port*port,rocker_tlv_cursor*cursor,void*arg
){
	uint16_t command=ROCKER_CMD_TYPE_OF_DPA_GROUP_DEL;
	uint32_t group=*(const uint32_t*)arg;
	size_t info;
	int r;
	(void)port;
	if((r=rocker_ofdpa_begin(cursor,command,&info)))return r;
	if(rocker_tlv_put(cursor,ROCKER_TLV_OF_DPA_GROUP_ID,&group,sizeof(group)))
		RET(EMSGSIZE);
	return rocker_tlv_nest_end(cursor,info);
}

static int rocker_ofdpa_command(
	rocker_port*port,int(*prepare)(rocker_port*,rocker_tlv_cursor*,void*)
){
	return rocker_command(
		port,prepare,NULL,NULL,ROCKER_OFDPA_COMMAND_TIMEOUT_MS
	);
}

static void rocker_ofdpa_delete_flow(
	rocker_port*port,enum rocker_ofdpa_cookie_kind kind
){
	uint64_t cookie=rocker_ofdpa_cookie(port,kind);
	(void)rocker_command(
		port,rocker_ofdpa_prepare_flow_delete,NULL,&cookie,
		ROCKER_OFDPA_COMMAND_TIMEOUT_MS
	);
}

static void rocker_ofdpa_delete_group(rocker_port*port,uint32_t group){
	(void)rocker_command(
		port,rocker_ofdpa_prepare_group_delete,NULL,&group,
		ROCKER_OFDPA_COMMAND_TIMEOUT_MS
	);
}

int rocker_ofdpa_port_init(rocker_port*port){
	bool cpu_group=false;
	bool port_group=false;
	bool acl=false;
	bool vlan=false;
	int r;
	if(unlikely(!port||!port->owner))RET(EINVAL);
	if(port->ofdpa_ready)return 0;
	port->internal_vlan=ROCKER_OFDPA_INTERNAL_VLAN_BASE+(uint16_t)port->number;
	if((r=rocker_ofdpa_command(port,rocker_ofdpa_prepare_cpu_group)))goto fail;
	cpu_group=true;
	if((r=rocker_ofdpa_command(port,rocker_ofdpa_prepare_port_group)))goto fail;
	port_group=true;
	if((r=rocker_ofdpa_command(port,rocker_ofdpa_prepare_acl)))goto fail;
	acl=true;
	if((r=rocker_ofdpa_command(port,rocker_ofdpa_prepare_vlan)))goto fail;
	vlan=true;
	if((r=rocker_ofdpa_command(port,rocker_ofdpa_prepare_ingress)))goto fail;
	port->ofdpa_ready=true;
	return 0;
fail:
	if(vlan)rocker_ofdpa_delete_flow(port,ROCKER_OFDPA_COOKIE_VLAN);
	if(acl)rocker_ofdpa_delete_flow(port,ROCKER_OFDPA_COOKIE_ACL);
	if(port_group)rocker_ofdpa_delete_group(port,rocker_ofdpa_port_group(port));
	if(cpu_group)rocker_ofdpa_delete_group(port,rocker_ofdpa_cpu_group(port));
	return r;
}

void rocker_ofdpa_port_fini(rocker_port*port){
	if(!port||!port->ofdpa_ready)return;
	port->ofdpa_ready=false;
	rocker_ofdpa_delete_flow(port,ROCKER_OFDPA_COOKIE_INGRESS);
	rocker_ofdpa_delete_flow(port,ROCKER_OFDPA_COOKIE_VLAN);
	rocker_ofdpa_delete_flow(port,ROCKER_OFDPA_COOKIE_ACL);
	rocker_ofdpa_delete_group(port,rocker_ofdpa_port_group(port));
	rocker_ofdpa_delete_group(port,rocker_ofdpa_cpu_group(port));
}
