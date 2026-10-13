/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "usb-adb"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<config.h>
#include<kernel/core/log.h>
#include"adb.h"

static adb_session*adb_find_session(adb_state*state,uint32_t local_id,uint32_t remote_id){
	if(!state||!local_id||!remote_id)return NULL;
	for(unsigned index=0;index<ARRAY_SIZE(state->sessions);index++){
		adb_session*session=&state->sessions[index];
		if(session->active&&session->local_id==local_id&&session->remote_id==remote_id)return session;
	}
	return NULL;
}

static adb_session*adb_allocate_session(adb_state*state,uint32_t remote_id){
	if(!state||!remote_id)return NULL;
	for(unsigned index=0;index<ARRAY_SIZE(state->sessions);index++){
		adb_session*session=&state->sessions[index];
		if(session->active)continue;
		memzero(session,sizeof(*session));
		session->active=true;
		session->remote_id=remote_id;
		session->local_id=state->next_local_id++;
		if(!state->next_local_id)state->next_local_id=1;
		return session;
	}
	return NULL;
}

static void adb_release_session(adb_session*session){
	if(session)memzero(session,sizeof(*session));
}

static int adb_send_connection(adb_state*state){
	static const char banner[]=
		"device::ro.product.name=AuxiliaryOS;ro.product.model=AuxiliaryOS;"
		"ro.product.device=sdm845;features=;";
	return adb_queue_message(
		state,ADB_COMMAND_CNXN,ADB_PROTOCOL_VERSION,ADB_MAX_PAYLOAD,
		banner,sizeof(banner)
	);
}

static int adb_send_stream(
	adb_state*state,adb_session*session,uint32_t command,
	const void*payload,size_t payload_length
){
	if(unlikely(!state||!session||!session->active))return EINVAL;
	return adb_queue_message(
		state,command,session->local_id,session->remote_id,
		payload,payload_length
	);
}

static size_t adb_trim_command(char*command,size_t length){
	while(length&&(command[length-1U]=='\0'||command[length-1U]=='\r'||command[length-1U]=='\n'))length--;
	command[length]='\0';
	return length;
}

static int adb_execute_command(
	adb_state*state,const void*payload,size_t payload_length,
	size_t*output_length,bool*exit_shell
){
	char*command;
	char*output;
	size_t output_size;
	size_t length;
	int written;
	if(unlikely(!state||!output_length||!exit_shell))return EINVAL;
	command=state->command_buffer;
	output=(char*)state->command_output;
	output_size=sizeof(state->command_output);
	length=MIN(payload_length,sizeof(state->command_buffer)-1U);
	memcpy(command,payload,length);
	length=adb_trim_command(command,length);
	*exit_shell=false;
	if(!length)written=snprintf(output,output_size,"auxiliary# ");
	else if(!strcmp(command,"help"))written=snprintf(
		output,output_size,
		"commands: help, uname -a, id, getprop ro.product.device, echo, exit\n"
	);
	else if(!strcmp(command,"uname -a"))written=snprintf(
		output,output_size,"AuxiliaryOS auxiliary %s aarch64\n",CONFIG_VERSION
	);
	else if(!strcmp(command,"id"))written=snprintf(
		output,output_size,"uid=0(root) gid=0(root) groups=0(root)\n"
	);
	else if(!strcmp(command,"getprop ro.product.device"))written=snprintf(output,output_size,"sdm845\n");
	else if(!strncmp(command,"echo ",5))written=snprintf(output,output_size,"%s\n",command+5);
	else if(!strcmp(command,"echo"))written=snprintf(output,output_size,"\n");
	else if(!strcmp(command,"exit")){
		*exit_shell=true;
		written=0;
	}else written=snprintf(output,output_size,"sh: %s: not found\n",command);
	if(written<0)return EIO;
	*output_length=MIN((size_t)written,output_size-1U);
	return 0;
}

static int adb_send_command_output(
	adb_state*state,adb_session*session,
	const void*command,size_t command_length,bool close_after_output
){
	size_t output_length;
	bool exit_shell;
	int r;
	if((r=adb_execute_command(
		state,command,command_length,&output_length,&exit_shell
	))!=0)return r;
	if(exit_shell){
		r=adb_send_stream(state,session,ADB_COMMAND_CLSE,NULL,0);
		adb_release_session(session);
		return r;
	}
	if(!output_length){
		if(!close_after_output)return 0;
		r=adb_send_stream(state,session,ADB_COMMAND_CLSE,NULL,0);
		adb_release_session(session);
		return r;
	}
	if((r=adb_send_stream(state,session,ADB_COMMAND_WRTE,state->command_output,output_length))!=0)return r;
	session->waiting_ack=true;
	session->close_after_ack=close_after_output;
	return 0;
}

static int adb_handle_open(
	adb_state*state,uint32_t remote_id,
	const void*payload,size_t payload_length
){
	char destination[ADB_COMMAND_BUFFER_SIZE];
	adb_session*session;
	size_t length=MIN(payload_length,sizeof(destination)-1U);
	int r;
	if(!remote_id)return EPROTO;
	memcpy(destination,payload,length);
	destination[length]='\0';
	length=adb_trim_command(destination,length);
	if(!(session=adb_allocate_session(state,remote_id)))return adb_queue_message(state,ADB_COMMAND_CLSE,0,remote_id,NULL,0);
	if(strncmp(destination,"shell:",6)){
		r=adb_send_stream(state,session,ADB_COMMAND_CLSE,NULL,0);
		adb_release_session(session);
		return r;
	}
	session->interactive=length==6U;
	if((r=adb_send_stream(state,session,ADB_COMMAND_OKAY,NULL,0))!=0){
		adb_release_session(session);
		return r;
	}
	return adb_send_command_output(
		state,session,destination+6,length-6U,
		!session->interactive
	);
}

static int adb_handle_okay(adb_state*state,uint32_t remote_id,uint32_t local_id){
	adb_session*session=adb_find_session(state,local_id,remote_id);
	int r;
	if(!session)return ENOENT;
	if(!session->waiting_ack)return 0;
	session->waiting_ack=false;
	if(!session->close_after_ack)return 0;
	r=adb_send_stream(state,session,ADB_COMMAND_CLSE,NULL,0);
	adb_release_session(session);
	return r;
}

static int adb_handle_write(
	adb_state*state,uint32_t remote_id,uint32_t local_id,
	const void*payload,size_t payload_length
){
	adb_session*session=adb_find_session(state,local_id,remote_id);
	int r;
	if(!session)return adb_queue_message(state,ADB_COMMAND_CLSE,local_id,remote_id,NULL,0);
	if((r=adb_send_stream(state,session,ADB_COMMAND_OKAY,NULL,0))!=0)return r;
	if(!session->interactive||!payload_length)return 0;
	return adb_send_command_output(state,session,payload,payload_length,false);
}

static int adb_handle_close(adb_state*state,uint32_t remote_id,uint32_t local_id){
	adb_session*session=adb_find_session(state,local_id,remote_id);
	int r;
	if(!session)return 0;
	r=adb_send_stream(state,session,ADB_COMMAND_CLSE,NULL,0);
	adb_release_session(session);
	return r;
}

int adb_protocol_receive(
	adb_state*state,const adb_message*message,
	const void*payload,size_t payload_length
){
	uint32_t command,arg0,arg1;
	if(unlikely(!state||!message||(!payload&&payload_length)))return EINVAL;
	command=usb_get_le32(&message->command);
	arg0=usb_get_le32(&message->arg0);
	arg1=usb_get_le32(&message->arg1);
	switch(command){
		case ADB_COMMAND_CNXN:
			adb_protocol_reset(state);
			return adb_send_connection(state);
		case ADB_COMMAND_AUTH:return adb_send_connection(state);
		case ADB_COMMAND_OPEN:return adb_handle_open(state,arg0,payload,payload_length);
		case ADB_COMMAND_OKAY:return adb_handle_okay(state,arg0,arg1);
		case ADB_COMMAND_WRTE:return adb_handle_write(state,arg0,arg1,payload,payload_length);
		case ADB_COMMAND_CLSE:return adb_handle_close(state,arg0,arg1);
		case ADB_COMMAND_SYNC:return 0;
		default:
			log_warn("unsupported ADB command 0x%08x",command);
			return ENOTSUP;
	}
}

void adb_protocol_reset(adb_state*state){
	if(!state)return;
	memzero(state->sessions,sizeof(state->sessions));
	state->next_local_id=1;
}
