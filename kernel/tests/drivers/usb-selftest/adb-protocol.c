/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<stdlib.h>
#include<string.h>
#include"../../../drivers/usb/gadget/adb/adb.h"
#include"usb-selftest-private.h"

static int adb_test_queue(usb_ep*ep,usb_request*request){
	(void)ep;
	(void)request;
	return 0;
}

static const usb_ep_ops adb_test_ep_ops={.queue=adb_test_queue};

static adb_tx_frame*adb_test_frame(adb_state*state,unsigned position){
	if(!state||position>=state->tx_count)return NULL;
	return &state->tx_frames[(state->tx_head+position)%ADB_TX_QUEUE_DEPTH];
}

static bool adb_test_frame_valid(const adb_tx_frame*frame,uint32_t command){
	uint32_t checksum=0;
	if(!frame||usb_get_le32(&frame->message.command)!=command)return false;
	if(usb_get_le32(&frame->message.data_length)!=frame->payload_length)return false;
	if(usb_get_le32(&frame->message.magic)!=(command^UINT32_MAX))return false;
	for(size_t index=0;index<frame->payload_length;index++)checksum+=frame->payload[index];
	return usb_get_le32(&frame->message.data_checksum)==checksum;
}

void test_usb_adb_protocol(void){
	usb_request request={.allocated=true};
	usb_ep endpoint={.name="adb-test-in",.ops=&adb_test_ep_ops,.address=0x81,.enabled=true};
	usb_function function={0};
	adb_state*state=zalloc(sizeof(*state));
	adb_message message={0};
	adb_tx_frame*connection,*okay,*output,*close;
	adb_session*session;
	uint32_t local_id;
	static const char destination[]="shell:uname -a";
	if(unlikely(!state)){
		check(false,"allocate ADB protocol self-test state");
		return;
	}
	request.ep=&endpoint;
	function.endpoints[1]=&endpoint;
	state->function=&function;
	state->in_request=&request;
	state->configured=true;
	spinlock_init(&state->tx_lock);
	adb_protocol_reset(state);
	message.command=usb_cpu_to_le32(ADB_COMMAND_CNXN);
	check(
		adb_protocol_receive(state,&message,NULL,0)==0&&state->tx_count==1U,
		"accept an ADB connection request and queue the device banner"
	);
	connection=adb_test_frame(state,0);
	check(
		adb_test_frame_valid(connection,ADB_COMMAND_CNXN)&&
		connection->payload_length>sizeof("device::")&&
		!memcmp(connection->payload,"device::",sizeof("device::")-1U),
		"encode a valid ADB CNXN response"
	);
	message=(adb_message){
		.command=usb_cpu_to_le32(ADB_COMMAND_OPEN),
		.arg0=usb_cpu_to_le32(7),
	};
	check(
		adb_protocol_receive(state,&message,destination,sizeof(destination))==0&&state->tx_count==3U,
		"open a non-interactive ADB shell command"
	);
	session=&state->sessions[0];
	local_id=session->local_id;
	okay=adb_test_frame(state,1);
	output=adb_test_frame(state,2);
	check(
		session->active&&session->remote_id==7U&&session->waiting_ack&&session->close_after_ack&&
		adb_test_frame_valid(okay,ADB_COMMAND_OKAY)&&
		adb_test_frame_valid(output,ADB_COMMAND_WRTE)&&
		output->payload_length>0&&memmem(output->payload,output->payload_length,"AuxiliaryOS",sizeof("AuxiliaryOS")-1U),
		"return an ADB shell command result and wait for host acknowledgement"
	);
	message=(adb_message){
		.command=usb_cpu_to_le32(ADB_COMMAND_OKAY),
		.arg0=usb_cpu_to_le32(7),
		.arg1=usb_cpu_to_le32(local_id),
	};
	check(
		adb_protocol_receive(state,&message,NULL,0)==0&&state->tx_count==4U&&!session->active,
		"close a completed non-interactive ADB shell stream"
	);
	close=adb_test_frame(state,3);
	check(adb_test_frame_valid(close,ADB_COMMAND_CLSE),"encode a valid ADB CLSE response");
	free(state);
}
