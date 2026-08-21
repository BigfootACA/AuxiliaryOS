/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* VirtIO console wire-format and queue-layout self test. */

#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include"../../drivers/serial/virtio-console/virtio-console.h"

static uint16_t virtio_console_selftest_le16(uint16_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap16(value);
#else
	return value;
#endif
}

static int virtio_console_selftest(void){
	uint8_t message[sizeof(virtio_console_control)+8U]={0};
	virtio_console_control*control=(virtio_console_control*)message;
	int failed=0;
#define check(_condition,_message) do{ \
	if(!(_condition)){ \
		failed++; \
		log_error("virtio-console selftest: %s",(_message)); \
	} \
}while(0)
	check(sizeof(virtio_console_config)==12,"configuration ABI size");
	check(offsetof(virtio_console_config,max_ports)==4,"configuration max_ports offset");
	check(sizeof(virtio_console_control)==8,"control ABI size");
	check(offsetof(virtio_console_control,event)==4,"control event offset");
	check(offsetof(virtio_console_control,value)==6,"control value offset");
	check(VIRTIO_ID_CONSOLE==3U,"device identifier");
	check(
		VIRTIO_CONSOLE_DEVICE_READY==0U&&
		VIRTIO_CONSOLE_PORT_ADD==1U&&
		VIRTIO_CONSOLE_PORT_REMOVE==2U&&
		VIRTIO_CONSOLE_PORT_READY==3U&&
		VIRTIO_CONSOLE_CONSOLE_PORT==4U&&
		VIRTIO_CONSOLE_RESIZE==5U&&
		VIRTIO_CONSOLE_PORT_OPEN==6U&&
		VIRTIO_CONSOLE_PORT_NAME==7U,
		"control event identifiers"
	);
	check(!virtio_console_control_message_valid(NULL,0),"reject null control message");
	check(!virtio_console_control_message_valid(control,sizeof(*control)-1U),"reject short control message");
	check(virtio_console_control_message_valid(control,sizeof(*control)),"accept control message");
	check(!virtio_console_control_message_valid(control,sizeof(*control)+1U),"reject long control message");
	control->event=virtio_console_selftest_le16(VIRTIO_CONSOLE_RESIZE);
	check(!virtio_console_control_message_valid(control,sizeof(*control)),"reject resize without payload");
	check(virtio_console_control_message_valid(control,sizeof(*control)+4U),"accept resize payload");
	check(!virtio_console_control_message_valid(control,sizeof(*control)+5U),"reject oversized resize payload");
	control->event=virtio_console_selftest_le16(VIRTIO_CONSOLE_PORT_NAME);
	check(virtio_console_control_message_valid(control,sizeof(*control)),"accept empty port name");
	check(virtio_console_control_message_valid(control,sizeof(message)),"accept port name payload");
	check(virtio_console_queue_port(0)==0U,"queue zero port mapping");
	check(virtio_console_queue_port(2)==0U,"control input port mapping");
	check(virtio_console_queue_port(4)==1U,"port one input mapping");
	check(virtio_console_queue_port(513)==255U,"last port output mapping");
	check(virtio_console_queue_input(0),"single-port input queue mapping");
	check(!virtio_console_queue_input(2),"control input queue exclusion");
	check(!virtio_console_queue_input(3),"control output queue exclusion");
	check(virtio_console_queue_input(4),"multiport input queue mapping");
	check(virtio_console_queue_input(512),"last port input queue mapping");
#undef check
	if(failed)log_error("VirtIO console self-test: %d failures",failed);
	else log_info("VirtIO console self-test: all checks passed");
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	virtio_console,"virtio-console","VirtIO console wire-format self test",
	virtio_console_selftest,SELFTEST_DEFAULT
);
