/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<linux/if_ether.h>
#include"../../../drivers/usb/gadget/cdc-ncm/ncm.h"
#include"../../../drivers/usb/gadget/composite/composite.h"
#include"usb-selftest-private.h"

typedef struct ncm_test_endpoint{
	usb_ep ep;
	usb_request*pending;
	unsigned queues;
}ncm_test_endpoint;

static int ncm_test_enable(usb_ep*ep,const usb_endpoint_descriptor*desc,
	const usb_ss_endpoint_comp_descriptor*comp){
	(void)ep;(void)desc;(void)comp;
	return 0;
}

static int ncm_test_disable(usb_ep*ep){
	ncm_test_endpoint*test=ep->driver_data;
	usb_request*request=test->pending;
	test->pending=NULL;
	if(request)usb_gadget_giveback_request(ep,request,ESHUTDOWN,0);
	return 0;
}

static int ncm_test_queue(usb_ep*ep,usb_request*request){
	ncm_test_endpoint*test=ep->driver_data;
	if(test->pending)return EBUSY;
	test->pending=request;test->queues++;
	return 0;
}

static const usb_ep_ops ncm_test_ops={
	.enable=ncm_test_enable,.disable=ncm_test_disable,.queue=ncm_test_queue,
};

static int ncm_test_receive(net_device*dev,uint16_t protocol,const void*packet,
	size_t length,const net_packet_info*info,void*opaque){
	unsigned*received=opaque;
	const uint8_t*data=packet;
	(void)dev;(void)protocol;(void)info;
	(*received)++;
	return length!=2?EPROTO:data[0]==1?EHOSTUNREACH:data[0]==2?ENETUNREACH:0;
}

static void ncm_test_datagrams(cdc_ncm_state*state){
	uint8_t ntb[84]={0x4e,0x43,0x4d,0x48,12,0,0,0,84,0,60,0};
	const uint8_t ndp[]={0x4e,0x43,0x4d,0x30,24,0,0,0};
	unsigned received=0;
	net_device_info before,after;
	net_packet_handler handler={.protocol=0x88b5,.receive=ncm_test_receive,.private=&received};
	memcpy(ntb+60,ndp,sizeof(ndp));
	for(unsigned i=0;i<3;i++){
		uint8_t*frame=ntb+12+i*16;
		memcpy(frame,state->netdev->dev_addr,6);frame[6]=2;frame[11]=0x44;
		frame[12]=0x88;frame[13]=0xb5;frame[14]=i+1;
		ntb[68+i*4]=12+i*16;ntb[70+i*4]=16;
	}
	int r=net_packet_handler_register(&handler);
	check(!r&&!netdev_set_up(state->netdev,true),"open NCM for datagram delivery tests");
	if(r)return;
	(void)netdev_get_info(state->netdev,&before);
	r=cdc_ncm_receive_ntb(state,ntb,sizeof(ntb));
	(void)netdev_get_info(state->netdev,&after);
	check(!r&&received==3&&after.stats.rx_dropped==before.stats.rx_dropped+2&&
		after.stats.rx_errors==before.stats.rx_errors&&after.stats.rx_packets==before.stats.rx_packets+1,
		"count unroutable datagrams as drops and deliver later packets in the same NTB");
	ntb[12]^=0x10;
	(void)netdev_get_info(state->netdev,&before);
	r=cdc_ncm_receive_ntb(state,ntb,sizeof(ntb));
	(void)netdev_get_info(state->netdev,&after);
	check(!r&&received==5&&after.stats.rx_dropped==before.stats.rx_dropped+2,
		"count an Ethernet destination filter drop without rejecting the NTB");
	ntb[68]=83;
	check(cdc_ncm_receive_ntb(state,ntb,sizeof(ntb))==EPROTO,
		"retain NTB framing errors independently of packet delivery");
	check(!net_packet_handler_unregister(&handler),"remove the NCM packet test handler");
}

static void ncm_test_framing(cdc_ncm_state*state){
	uint8_t frame[CDC_NCM_MAX_FRAME];
	const size_t sizes[]={ETH_HLEN,CDC_NCM_MAX_FRAME};
	size_t length;
	memset(frame,0xa5,sizeof(frame));
	for(unsigned i=0;i<ARRAY_SIZE(sizes);i++){
		uint16_t sequence=state->sequence;
		size_t ndp=round_up(12U+sizes[i],4U);
		int r=cdc_ncm_build_ntb(state,frame,sizes[i],&length);
		const uint8_t*data=state->in_buffer;
		check(!r&&length==ndp+16U&&length<=state->ntb_input_size&&
			usb_get_le32(data)==CDC_NCM_NTH16_SIGNATURE&&usb_get_le16(data+4)==12&&
			usb_get_le16(data+6)==sequence&&usb_get_le16(data+8)==length&&usb_get_le16(data+10)==ndp,
			"NCM NTH16 describes the actual block within the negotiated IN limit");
		check(usb_get_le32(data+ndp)==CDC_NCM_NDP16_SIGNATURE&&usb_get_le16(data+ndp+4)==16&&
			!usb_get_le16(data+ndp+6)&&usb_get_le16(data+ndp+8)==12&&
			usb_get_le16(data+ndp+10)==sizes[i]&&!usb_get_le32(data+ndp+12)&&
			!memcmp(data+12,frame,sizes[i]),"NCM NDP16 records the full datagram and a zero terminator");
		bool padding=true;
		for(size_t j=12U+sizes[i];j<ndp;j++)if(data[j])padding=false;
		check(padding,"zero NCM alignment padding before the NDP");
	}
	uint32_t limit=state->ntb_input_size;
	uint16_t sequence=state->sequence;
	__atomic_store_n(&state->ntb_input_size,32,__ATOMIC_RELEASE);
	check(cdc_ncm_build_ntb(state,frame,ETH_HLEN,&length)==EMSGSIZE&&state->sequence==sequence,
		"reject a block exceeding the IN budget before consuming its sequence");
	__atomic_store_n(&state->ntb_input_size,limit,__ATOMIC_RELEASE);
}

static void ncm_test_input_size(usb_composite_state*composite,ncm_test_endpoint*out){
	usb_function*function=&composite->functions[0];
	cdc_ncm_state*state=function->private;
	ncm_test_endpoint control={0};
	control.ep=(usb_ep){.ops=&ncm_test_ops,.driver_data=&control};
	composite->gadget->ep0=&control.ep;
	composite->gadget->driver_data=composite;
	composite->control_request=usb_ep_alloc_request(&control.ep);
	check(composite->control_request,"allocate NCM size negotiation request");
	if(!composite->control_request)goto done;
	usb_ctrlrequest setup={.bRequestType=0xa1,.bRequest=0x80,
		.wIndex=usb_cpu_to_le16(2),.wLength=usb_cpu_to_le16(sizeof(state->parameters))};
	int r=function->driver->setup(function,&setup);
	usb_request*request=control.pending;
	check(!r&&request&&usb_get_le32((uint8_t*)request->buf+4)==CDC_NCM_NTB_SIZE&&
		usb_get_le32((uint8_t*)request->buf+16)==CDC_NCM_NTB_SIZE,"advertise independent NCM IN and OUT maxima");
	if(r||!request)goto done;
	control.pending=NULL;
	usb_gadget_giveback_request(&control.ep,request,0,request->length);
	setup.bRequestType=0x21;setup.bRequest=0x86;setup.wLength=usb_cpu_to_le16(4);
	r=function->driver->setup(function,&setup);
	request=control.pending;
	check(!r&&request,"submit SET_NTB_INPUT_SIZE through the actual control callback");
	if(r||!request)goto done;
	uint32_t size=usb_cpu_to_le32(2048);
	memcpy(request->buf,&size,sizeof(size));
	control.pending=NULL;
	usb_gadget_giveback_request(&control.ep,request,0,4);
	check(state->ntb_input_size==2048,"accept the host negotiated NCM IN size");
	request=out->pending;out->pending=NULL;
	if(request)usb_gadget_giveback_request(&out->ep,request,0,0);
	check(out->pending&&out->pending->length==CDC_NCM_NTB_SIZE,
		"negotiating a smaller IN size preserves the advertised OUT receive capacity");
	setup.bRequestType=0xa1;setup.bRequest=0x85;
	r=function->driver->setup(function,&setup);
	request=control.pending;
	check(!r&&request&&usb_get_le32(request->buf)==2048,"GET_NTB_INPUT_SIZE returns the negotiated IN limit");
	if(r||!request)goto done;
	control.pending=NULL;
	usb_gadget_giveback_request(&control.ep,request,0,4);
	ncm_test_framing(state);
done:
	(void)ncm_test_disable(&control.ep);
	if(composite->control_request)usb_ep_free_request(&control.ep,composite->control_request);
	composite->control_request=NULL;
	composite->gadget->ep0=NULL;
	composite->gadget->driver_data=NULL;
}

void test_usb_ncm_lifecycle(void){
	ncm_test_endpoint endpoints[3]={0};
	usb_gadget gadget={.speed=USB_SPEED_HIGH};
	usb_composite_state*composite=zalloc(sizeof(*composite));
	const usb_function_driver*driver=NULL;
	uint8_t string[64];
	char device_mac[13];
	size_t length;
	int r;
	FOREACH_INITDATA(INITDATA_USB_FUNCTION,item){
		const usb_function_driver*candidate=item.data->value;
		if(candidate&&!strcmp(candidate->name,"cdc-ncm"))driver=candidate;
	}
	check(driver&&composite,"allocate NCM lifecycle test");
	if(!driver||!composite){free(composite);return;}
	composite->gadget=&gadget;composite->function_count=1;
	usb_function*function=&composite->functions[0];
	*function=(usb_function){.gadget=&gadget,.driver=driver,.endpoint_count=3,.first_interface=2};
	for(unsigned i=0;i<3;i++){
		endpoints[i].ep=(usb_ep){.ops=&ncm_test_ops,.address=i==1?1:USB_DIR_IN|(i?2:1),
			.maxpacket_limit=1024,.driver_data=&endpoints[i],
			.caps={.type_bulk=true,.type_int=true,.dir_in=i!=1,.dir_out=i==1}};
		function->endpoints[i]=&endpoints[i].ep;
	}
	r=driver->bind(function);
	check(!r,"bind the actual NCM function");
	if(r)goto done;
	cdc_ncm_state*state=function->private;
	uint8_t descriptors[128];
	unsigned alternates=0;
	bool protocol_valid=true;
	r=driver->describe(function,USB_SPEED_HIGH,false,descriptors,sizeof(descriptors),&length);
	for(size_t offset=0;!r&&offset+2<=length;){
		uint8_t size=descriptors[offset];
		if(size<2||size>length-offset){protocol_valid=false;break;}
		if(descriptors[offset+1]==USB_DT_INTERFACE&&size>=9&&
		   descriptors[offset+5]==USB_CLASS_CDC_DATA){
			protocol_valid&=descriptors[offset+7]==1;
			if(descriptors[offset+3]<2)alternates|=1U<<descriptors[offset+3];
			else protocol_valid=false;
		}
		offset+=size;
	}
	check(!r&&protocol_valid&&alternates==3,
		"advertise NTB protocol on both NCM data interface alternates");
	for(unsigned i=0;i<6;i++)snprintf(device_mac+i*2,sizeof(device_mac)-i*2,"%02X",state->netdev->dev_addr[i]);
	r=usb_composite_copy_descriptor(composite,USB_DT_STRING,CDC_NCM_MAC_STRING,0x0409,string,sizeof(string),&length);
	bool matches=!r&&length==26;
	for(unsigned i=0;matches&&i<12;i++)matches=string[2+i*2]==state->host_mac[i]&&!string[3+i*2];
	check(matches&&strcmp(device_mac,state->host_mac),"advertise the NCM host MAC independently of the device MAC");
	check(!driver->set_configuration(function,1)&&!driver->set_interface(function,3,1)&&
		endpoints[0].pending==state->notification_request,"queue the initial NCM connection notification");
	uint8_t notice[8];memcpy(notice,state->notification,sizeof(notice));
	check(!driver->set_interface(function,3,0),"disable NCM data while notification is owned by the host");
	errno=0;
	r=driver->set_interface(function,3,1);
	check(!r&&errno!=EINVAL&&endpoints[0].queues==1&&state->notification_request->queued&&
		!memcmp(notice,state->notification,sizeof(notice)),"alternate changes preserve the pending NCM notification without resubmitting it");
	usb_request*request=endpoints[0].pending;endpoints[0].pending=NULL;
	usb_gadget_giveback_request(&endpoints[0].ep,request,0,8);
	check(!driver->set_interface(function,3,0)&&!driver->set_interface(function,3,1)&&
		endpoints[0].queues==2,"queue a fresh NCM notice after the preceding completion");
	ncm_test_input_size(composite,&endpoints[1]);
	ncm_test_datagrams(state);
	check(!driver->set_configuration(function,0)&&!endpoints[0].pending&&
		!state->notification_request->queued,"configuration teardown retires NCM notification ownership");
	driver->unbind(function);
done:
	free(composite);
}
