/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "qcom-pmic-fixture"
#include"qcom-pmic-fixture.h"
#include<errno.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>

static qcom_pmic_fixture_chunk*fixture_chunk(qcom_pmic_fixture*fixture,uint8_t sid,uint16_t page,bool create){
	qcom_pmic_fixture_chunk*chunks;
	for(size_t i=0;i<fixture->chunk_count;i++)
		if(fixture->chunks[i].sid==sid&&fixture->chunks[i].page==page)
			return &fixture->chunks[i];
	if(!create)return NULL;
	if(fixture->chunk_count>=fixture->chunk_capacity){
		size_t capacity=fixture->chunk_capacity?fixture->chunk_capacity*2U:64U;
		chunks=realloc(fixture->chunks,capacity*sizeof(*chunks));
		if(!chunks)return NULL;
		fixture->chunks=chunks;
		fixture->chunk_capacity=capacity;
	}
	chunks=&fixture->chunks[fixture->chunk_count++];
	memzero(chunks,sizeof(*chunks));
	chunks->sid=sid;
	chunks->page=page;
	return chunks;
}

static void fixture_event(qcom_pmic_fixture*fixture,qcom_pmic_fixture_event_type type,uint8_t opcode,uint8_t sid,uint16_t address,size_t length){
	qcom_pmic_fixture_event*event;
	if(fixture->event_count>=QCOM_PMIC_FIXTURE_EVENTS)return;
	event=&fixture->events[fixture->event_count++];
	*event=(qcom_pmic_fixture_event){
		.type=type,.sid=sid,.opcode=opcode,.address=address,.length=length,
	};
}

static int fixture_error(qcom_pmic_fixture*fixture,qcom_pmic_fixture_event_type type,uint8_t sid,uint16_t address){
	for(size_t i=0;i<QCOM_PMIC_FIXTURE_FAULTS;i++){
		qcom_pmic_fixture_fault*fault=&fixture->faults[i];
		int error;
		if(!fault->used||(!fault->any_sid&&fault->sid!=sid)||(!fault->any_address&&fault->address!=address))continue;
		error=type==QCOM_PMIC_FIXTURE_READ?fault->read_error:
			(type==QCOM_PMIC_FIXTURE_WRITE?fault->write_error:fault->command_error);
		if(error)return error;
	}
	return 0;
}

static int fixture_command(spmi_controller*controller,uint8_t opcode,uint8_t sid){
	qcom_pmic_fixture*fixture=controller->private;
	int r;
	fixture_event(fixture,QCOM_PMIC_FIXTURE_COMMAND,opcode,sid,0,0);
	if((r=fixture_error(fixture,QCOM_PMIC_FIXTURE_COMMAND,sid,0)))return r;
	return 0;
}

static int fixture_read(spmi_controller*controller,uint8_t opcode,uint8_t sid,uint16_t address,uint8_t*buffer,size_t length){
	qcom_pmic_fixture*fixture=controller->private;
	int r;
	fixture_event(fixture,QCOM_PMIC_FIXTURE_READ,opcode,sid,address,length);
	if((r=fixture_error(fixture,QCOM_PMIC_FIXTURE_READ,sid,address)))return r;
	while(length){
		uint16_t page=address>>4;
		unsigned offset=address&15U;
		size_t chunk=MIN(length,16U-offset);
		qcom_pmic_fixture_chunk*data=fixture_chunk(fixture,sid,page,false);
		if(data)memcpy(buffer,data->data+offset,chunk);
		else memset(buffer,0,chunk);
		address=(uint16_t)(address+chunk);
		buffer+=chunk;
		length-=chunk;
	}
	return 0;
}

static int fixture_write(spmi_controller*controller,uint8_t opcode,uint8_t sid,uint16_t address,const uint8_t*buffer,size_t length){
	qcom_pmic_fixture*fixture=controller->private;
	int r;
	fixture_event(fixture,QCOM_PMIC_FIXTURE_WRITE,opcode,sid,address,length);
	if((r=fixture_error(fixture,QCOM_PMIC_FIXTURE_WRITE,sid,address)))return r;
	while(length){
		uint16_t page=address>>4;
		unsigned offset=address&15U;
		size_t chunk=MIN(length,16U-offset);
		qcom_pmic_fixture_chunk*data=fixture_chunk(fixture,sid,page,true);
		if(!data)return ENOMEM;
		memcpy(data->data+offset,buffer,chunk);
		address=(uint16_t)(address+chunk);
		buffer+=chunk;
		length-=chunk;
	}
	return 0;
}

static int fixture_masked_write(spmi_controller*controller,uint8_t sid,uint16_t address,const uint8_t*value,const uint8_t*mask,size_t length){
	uint8_t current[SPMI_DEFAULT_MAX_TRANSFER];
	int r;
	if(!value||!mask||!length||length>sizeof(current)||(size_t)address+length>UINT16_MAX+1ULL)return EINVAL;
	if((r=fixture_read(controller,SPMI_CMD_EXT_READL,sid,address,current,length)))return r;
	for(size_t i=0;i<length;i++)current[i]=(current[i]&~mask[i])|(value[i]&mask[i]);
	return fixture_write(controller,SPMI_CMD_EXT_WRITEL,sid,address,current,length);
}

static const spmi_controller_ops fixture_ops={
	.command=fixture_command,
	.read=fixture_read,
	.write=fixture_write,
	.masked_write=fixture_masked_write,
};

int qcom_pmic_fixture_init(qcom_pmic_fixture*fixture,fdt tree,int node,const char*name){
	if(!fixture||!tree||node<0)return EINVAL;
	memzero(fixture,sizeof(*fixture));
	fixture->tree=tree;
	snprintf(fixture->dev.id,sizeof(fixture->dev.id),"%s",name?name:"qcom-pmic-fixture");
	fixture->dev.of=(of_node){.fdt=&fixture->tree,.node=node};
	fixture->controller=(spmi_controller){
		.dev=&fixture->dev,
		.node={.fdt=&fixture->tree,.node=node},
		.ops=&fixture_ops,
		.private=fixture,
		.max_transfer=SPMI_DEFAULT_MAX_TRANSFER,
	};
	snprintf(fixture->controller.name,sizeof(fixture->controller.name),"%s",name?name:"qcom-pmic-fixture");
	spinlock_init(&fixture->controller.lock);
	return 0;
}

int qcom_pmic_fixture_register(qcom_pmic_fixture*fixture){
	int r;
	if(!fixture||fixture->registered)return EINVAL;
	if((r=spmi_controller_register(&fixture->controller)))return r;
	fixture->registered=true;
	return 0;
}

int qcom_pmic_fixture_unregister(qcom_pmic_fixture*fixture){
	int r;
	if(!fixture)return EINVAL;
	if(fixture->registered){
		if((r=spmi_controller_unregister(&fixture->controller)))return r;
		fixture->registered=false;
	}
	free(fixture->chunks);
	fixture->chunks=NULL;
	fixture->chunk_count=fixture->chunk_capacity=0;
	return 0;
}

void qcom_pmic_fixture_clear_events(qcom_pmic_fixture*fixture){
	if(fixture)fixture->event_count=0;
}

int qcom_pmic_fixture_set_fault(qcom_pmic_fixture*fixture,int sid,int address,int read_error,int write_error,int command_error){
	if(!fixture||sid<0||sid>=QCOM_PMIC_FIXTURE_SIDS||address<0||address>UINT16_MAX)return EINVAL;
	for(size_t i=0;i<QCOM_PMIC_FIXTURE_FAULTS;i++)if(!fixture->faults[i].used){
		fixture->faults[i]=(qcom_pmic_fixture_fault){
			.used=true,.sid=(uint8_t)sid,.address=(uint16_t)address,
			.read_error=read_error,.write_error=write_error,.command_error=command_error,
		};
		return 0;
	}
	return ENOSPC;
}

int qcom_pmic_fixture_any_fault(qcom_pmic_fixture*fixture,int read_error,int write_error,int command_error){
	if(!fixture)return EINVAL;
	for(size_t i=0;i<QCOM_PMIC_FIXTURE_FAULTS;i++)if(!fixture->faults[i].used){
		fixture->faults[i]=(qcom_pmic_fixture_fault){
			.used=true,.any_sid=true,.any_address=true,
			.read_error=read_error,.write_error=write_error,.command_error=command_error,
		};
		return 0;
	}
	return ENOSPC;
}

int qcom_pmic_fixture_fill(qcom_pmic_fixture*fixture,uint8_t sid,uint16_t address,const void*buffer,size_t length){
	if(!fixture||sid>=QCOM_PMIC_FIXTURE_SIDS||!buffer||!length||(size_t)address+length>UINT16_MAX+1ULL)return EINVAL;
	return fixture_write(&fixture->controller,SPMI_CMD_EXT_WRITEL,sid,address,buffer,length);
}

int qcom_pmic_fixture_read(qcom_pmic_fixture*fixture,uint8_t sid,uint16_t address,void*buffer,size_t length){
	if(!fixture||sid>=QCOM_PMIC_FIXTURE_SIDS||!buffer||!length||(size_t)address+length>UINT16_MAX+1ULL)return EINVAL;
	return fixture_read(&fixture->controller,SPMI_CMD_EXT_READL,sid,address,buffer,length);
}

int qcom_pmic_fixture_bind(qcom_pmic_fixture*fixture,spmi_device*spmi,device*dev,of_node node,uint8_t sid){
	if(!fixture||!spmi||!dev||sid>=QCOM_PMIC_FIXTURE_SIDS)return EINVAL;
	*spmi=(spmi_device){
		.dev=dev,.controller=&fixture->controller,.node=node,.sid=sid,
	};
	return 0;
}
