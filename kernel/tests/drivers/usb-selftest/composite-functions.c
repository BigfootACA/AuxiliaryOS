/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<string.h>
#include<kernel/usb/usb-composite.h>
#include"usb-selftest-private.h"
#include "../../../drivers/usb/gadget/composite/composite.h"

typedef struct composite_function_expectation{
	const char*name;
	unsigned order;
	unsigned interfaces;
	unsigned endpoints;
	const char*compatible_id;
	const char*sub_compatible_id;
	const char*interface_guid;
}composite_function_expectation;

static const composite_function_expectation composite_expected[]={
	{ "rndis", 5, 2, 3, "RNDIS", "5162001", NULL },
	{"diagnostic",10,1,2,NULL,NULL,NULL},
	{"fastboot",11,1,2,NULL,NULL,NULL},
	{"cdc-acm",20,2,3,NULL,NULL,NULL},
	{"cdc-ecm",30,2,3,NULL,NULL,NULL},
	{"cdc-ncm",40,2,3,"WINNCM",NULL,NULL},
	{"adb",50,1,2,"WINUSB",NULL,"{F72FE0D4-CBCB-407D-8814-9ED673D0DD6B}"},
};

static bool composite_os_string_equal(const char*actual,const char*expected){
	if(!actual||!expected)return actual==expected;
	return !strcmp(actual,expected);
}

static bool composite_os_expectation(const usb_os_descriptor*os,unsigned index){
	const composite_function_expectation*expected=&composite_expected[index];
	if(!os)return !expected->compatible_id&&
		!expected->sub_compatible_id&&!expected->interface_guid;
	return composite_os_string_equal(os->compatible_id,expected->compatible_id)&&
		composite_os_string_equal(os->sub_compatible_id,expected->sub_compatible_id)&&
		composite_os_string_equal(os->interface_guid,expected->interface_guid);
}

static int composite_expected_index(const char*name){
	if(!name)return -1;
	for(size_t index=0;index<ARRAY_SIZE(composite_expected);index++)
		if(!strcmp(name,composite_expected[index].name))return (int)index;
	return -1;
}

static bool composite_descriptor_valid(
	const usb_function*function,bool other_speed,uint16_t bulk_packet
){
	uint8_t buffer[256];
	unsigned interface_mask=0,endpoint_mask=0;
	unsigned expected_interfaces;
	size_t length=0,position=0;
	int r;
	if(unlikely(!function||!function->driver))return false;
	memzero(buffer,sizeof(buffer));
	r=function->driver->describe(
		(usb_function*)function,USB_SPEED_HIGH,other_speed,
		buffer,sizeof(buffer),&length
	);
	if(r||!length||length>sizeof(buffer))return false;
	while(position<length){
		uint8_t item_length;
		uint8_t type;
		if(length-position<2U)return false;
		item_length=buffer[position];
		type=buffer[position+1U];
		if(item_length<2U||item_length>length-position)return false;
		if(type==USB_DT_INTERFACE){
			uint8_t number;
			if(item_length<sizeof(usb_interface_descriptor))return false;
			number=buffer[position+2U];
			if(number<function->first_interface||number>=function->first_interface+function->driver->interface_count)
				return false;
			interface_mask|=1U<<number;
		}else if(type==USB_DT_ENDPOINT){
			uint8_t address;
			uint8_t attributes;
			uint16_t packet;
			unsigned index;
			if(item_length<sizeof(usb_endpoint_descriptor))return false;
			address=buffer[position+2U];
			attributes=buffer[position+3U]&0x03U;
			packet=(uint16_t)buffer[position+4U]|((uint16_t)buffer[position+5U]<<8);
			for(index=0;index<function->endpoint_count;index++)
				if(function->endpoints[index]->address==address)break;
			if(index>=function->endpoint_count||(endpoint_mask&(1U<<index)))return false;
			if(attributes!=function->driver->endpoints[index].type)return false;
			if(attributes==USB_ENDPOINT_XFER_BULK&&packet!=bulk_packet)return false;
			endpoint_mask|=1U<<index;
		}
		position+=item_length;
	}
	expected_interfaces=((1U<<function->driver->interface_count)-1U)<<function->first_interface;
	return interface_mask==expected_interfaces&&endpoint_mask==(1U<<function->endpoint_count)-1U;
}

static void composite_test_driver(
	const usb_function_driver*driver,unsigned*first_interface,
	unsigned*next_in,unsigned*next_out
){
	usb_ep endpoints[USB_FUNCTION_MAX_ENDPOINTS];
	usb_function function={.driver=driver,.first_interface=(uint8_t)*first_interface};
	memzero(endpoints,sizeof(endpoints));
	for(unsigned index=0;index<driver->endpoint_count;index++){
		const usb_function_endpoint*requirement=&driver->endpoints[index];
		usb_ep*endpoint=&endpoints[index];
		if(requirement->direction==USB_DIR_IN){
			if(*next_in>=16U)continue;
			endpoint->address=(uint8_t)(USB_DIR_IN|(*next_in)++);
		}else{
			if(*next_out>=16U)continue;
			endpoint->address=(uint8_t)(*next_out)++;
		}
		function.endpoints[index]=endpoint;
		function.endpoint_count++;
	}
	check(
		function.endpoint_count==driver->endpoint_count&&
		composite_descriptor_valid(&function,false,512U),
		"generate valid high-speed descriptors for a registered composite function"
	);
	check(
		function.endpoint_count==driver->endpoint_count&&
		composite_descriptor_valid(&function,true,64U),
		"generate valid other-speed descriptors for a registered composite function"
	);
	*first_interface+=driver->interface_count;
}

static void composite_test_selection(const usb_function_driver *const *all)
{
	const usb_function_driver *drivers[ARRAY_SIZE(composite_expected)];
	const usb_function_driver *diagnostic = all[composite_expected_index("diagnostic")];
	const usb_function_driver *ncm = all[composite_expected_index("cdc-ncm")];
	static const char *const invalid[] = {
		"diagnostic,diagnostic", "unknown", "diagnostic,", ",diagnostic", "diagnostic,,adb",
	};
	static const int errors[] = { EEXIST, ENOENT, EINVAL, EINVAL, EINVAL };
	unsigned int count = ARRAY_SIZE(drivers);

	check(!strcmp(all[0]->name, "rndis"),
	      "place RNDIS at the first composite interface for Windows");
	memcpy(drivers, all, sizeof(drivers));
	check(!usb_composite_select_drivers(NULL, drivers, &count) &&
	      count == ARRAY_SIZE(drivers) && !memcmp(drivers, all, sizeof(drivers)),
	      "absent function selection preserves the complete composition");
	check(!usb_composite_select_drivers("cdc-ncm,diagnostic", drivers, &count) &&
	      count == 2 && drivers[0] == diagnostic && drivers[1] == ncm,
	      "explicit selection preserves registered function order");
	count = ARRAY_SIZE(drivers);
	memcpy(drivers, all, sizeof(drivers));
	check(!usb_composite_select_drivers("diagnostic", drivers, &count) &&
	      count == 1 && drivers[0] == diagnostic, "select a single diagnostic function");
	for (unsigned int i = 0; i < ARRAY_SIZE(invalid); i++) {
		count = ARRAY_SIZE(drivers);
		memcpy(drivers, all, sizeof(drivers));
		check(usb_composite_select_drivers(invalid[i], drivers, &count) == errors[i] &&
		      count == ARRAY_SIZE(drivers) && !memcmp(drivers, all, sizeof(drivers)),
		      "invalid selection preserves the caller's composition");
	}
	count = USB_COMPOSITE_MAX_FUNCTIONS + 1;
	check(usb_composite_select_drivers("diagnostic", drivers, &count) == EINVAL,
	      "reject an oversized composition before reading its entries");
}

static bool composite_os_id_equal(const uint8_t*data,const char*text){
	size_t length=text?strlen(text):0;
	if(length>8||(length&&memcmp(data,text,length)))return false;
	for(size_t index=length;index<8;index++)
		if(data[index])return false;
	return true;
}

static bool composite_os_utf16_equal(
	const uint8_t*data,size_t length,const char*text,unsigned terminators
){
	size_t text_length=strlen(text);
	if(length!=(text_length+terminators)*2U)return false;
	for(size_t index=0;index<text_length;index++)
		if(data[index*2U]!=(uint8_t)text[index]||data[index*2U+1U])return false;
	for(unsigned index=0;index<terminators;index++)
		if(data[(text_length+index)*2U]||data[(text_length+index)*2U+1U])return false;
	return true;
}

static bool composite_bos_layout(
	const uint8_t*data,size_t length,unsigned*types,unsigned*caps
){
	unsigned mask=0,count=0;
	size_t position=5;
	if(!data||!types||!caps||length<5||data[0]!=5||
	   data[1]!=USB_DT_BOS||(size_t)usb_get_le16(data+2)!=length)return false;
	while(position<length){
		uint8_t cap_length=data[position];
		if(cap_length<3||cap_length>length-position)return false;
		if(data[position+1]!=USB_DT_DEVICE_CAPABILITY)return false;
		mask|=1U<<data[position+2],count++;
		position+=cap_length;
	}
	if(position!=length||data[4]!=count)return false;
	*types=mask,*caps=count;
	return true;
}

typedef struct composite_setup_test_state{
	usb_ep ep0;
	usb_gadget gadget;
	usb_request*queued;
}composite_setup_test_state;

static composite_setup_test_state*composite_setup_state(usb_ep*ep){
	return ep&&ep->gadget?ep->gadget->controller_data:NULL;
}

static int composite_setup_ep_queue(usb_ep*ep,usb_request*request){
	composite_setup_test_state*state=composite_setup_state(ep);
	if(!state||state->queued)return EBUSY;
	state->queued=request;
	return 0;
}

static int composite_setup_ep_dequeue(usb_ep*ep,usb_request*request){
	composite_setup_test_state*state=composite_setup_state(ep);
	if(!state||state->queued!=request)return ENOENT;
	state->queued=NULL;
	usb_gadget_giveback_request(ep,request,ECANCELED,0);
	return 0;
}

static const usb_ep_ops composite_setup_ep_ops={
	.queue=composite_setup_ep_queue,
	.dequeue=composite_setup_ep_dequeue,
};

static int composite_setup_pullup(usb_gadget*gadget,bool connected){
	(void)gadget,(void)connected;
	return 0;
}

static int composite_setup_start(usb_gadget*gadget,usb_gadget_driver*driver){
	(void)gadget,(void)driver;
	return 0;
}

static int composite_setup_stop(usb_gadget*gadget){
	(void)gadget;
	return 0;
}

static const usb_gadget_ops composite_setup_ops={
	.pullup=composite_setup_pullup,
	.udc_start=composite_setup_start,
	.udc_stop=composite_setup_stop,
};

static int composite_setup_bind(usb_gadget*gadget,usb_gadget_driver*driver){
	(void)gadget,(void)driver;
	return 0;
}

static void composite_setup_unbind(usb_gadget*gadget){
	(void)gadget;
}

static int composite_setup_dispatch(
	composite_setup_test_state*setup,usb_composite_state*state,
	const usb_ctrlrequest*request,size_t*length
){
	uint8_t response[8];
	size_t response_length;
	bool internal;
	int r;
	setup->queued=NULL;
	state->gadget=&setup->gadget;
	setup->gadget.driver_data=state;
	r=usb_gadget_dispatch_setup(
		&setup->gadget,request,response,sizeof(response),
		&response_length,&internal
	);
	*length=setup->queued?setup->queued->length:0;
	return r;
}

static void composite_setup_complete(composite_setup_test_state*setup){
	if(!setup->queued)return;
	usb_gadget_giveback_request(
		&setup->ep0,setup->queued,0,setup->queued->length
	);
	setup->queued=NULL;
}

static void composite_test_power_budget(void){
	const usb_speed speeds[]={USB_SPEED_FULL,USB_SPEED_HIGH,USB_SPEED_SUPER};
	usb_gadget gadget={0};
	static usb_composite_state state;
	usb_config_descriptor descriptor;
	size_t length;
	memzero(&state,sizeof(state));
	state.gadget=&gadget;
	for(unsigned i=0;i<ARRAY_SIZE(speeds);i++){
		gadget.speed=speeds[i];
		unsigned unit=speeds[i]>=USB_SPEED_SUPER?8U:2U;
		check(!usb_composite_copy_descriptor(&state,USB_DT_CONFIG,0,0,&descriptor,
			sizeof(descriptor),&length)&&length==sizeof(descriptor)&&
			descriptor.bmAttributes==USB_CONFIG_ATT_ONE&&descriptor.bMaxPower&&
			descriptor.bMaxPower*unit<=100U,
			"fit a bus-powered configuration within a 100 mA hub port budget");
		if(speeds[i]>=USB_SPEED_SUPER)continue;
		check(!usb_composite_copy_descriptor(&state,USB_DT_OTHER_SPEED_CONFIG,0,0,&descriptor,
			sizeof(descriptor),&length)&&descriptor.bMaxPower&&descriptor.bMaxPower*2U<=100U,
			"keep the other-speed configuration within the same hub port budget");
	}
	state.gadget=NULL;
}

static void composite_test_adb_superspeed(const usb_function_driver*driver){
	usb_ep endpoint_in={.address=USB_DIR_IN|1U},endpoint_out={.address=USB_DIR_OUT|1U};
	usb_gadget gadget={.max_speed=USB_SPEED_SUPER_PLUS,.speed=USB_SPEED_SUPER_PLUS};
	usb_function function={.driver=driver,.gadget=&gadget,.endpoint_count=2};
	uint8_t buffer[64];
	size_t length=0;
	function.endpoints[0]=&endpoint_out;
	function.endpoints[1]=&endpoint_in;
	check(!driver->describe(
		      &function,USB_SPEED_SUPER_PLUS,false,buffer,sizeof(buffer),&length)&&
	      length==23,
	      "build the SS ADB function descriptors");
	check(!usb_composite_add_superspeed_companions(buffer,sizeof(buffer),&length)&&
	      length==35,
	      "add one companion after each ADB bulk endpoint");
	check(buffer[0]==9&&buffer[1]==USB_DT_INTERFACE&&buffer[4]==2&&
	      buffer[5]==USB_CLASS_VENDOR_SPEC&&buffer[6]==0x42&&buffer[7]==1&&buffer[8]==0&&
	      buffer[9]==7&&buffer[10]==USB_DT_ENDPOINT&&buffer[11]==(USB_DIR_OUT|1U)&&
	      buffer[12]==USB_ENDPOINT_XFER_BULK&&buffer[13]==0&&buffer[14]==4&&
	      buffer[16]==6&&buffer[17]==USB_DT_SS_ENDPOINT_COMP&&
	      buffer[18]==0&&buffer[19]==0&&buffer[20]==0&&buffer[21]==0&&
	      buffer[22]==7&&buffer[23]==USB_DT_ENDPOINT&&buffer[24]==(USB_DIR_IN|1U)&&
	      buffer[25]==USB_ENDPOINT_XFER_BULK&&buffer[26]==0&&buffer[27]==4&&
	      buffer[29]==6&&buffer[30]==USB_DT_SS_ENDPOINT_COMP&&
	      buffer[31]==0&&buffer[32]==0&&buffer[33]==0&&buffer[34]==0,
	      "expose the Linux ADB interface and valid zero-extra-burst SS endpoints");
}

static void composite_test_config_params(usb_gadget *gadget, struct usb_dcd_config_params *params)
{
	(void)gadget;
	params->besl_baseline = 1;
	params->besl_deep = 2;
	params->bU1devExitLat = 0;
	params->bU2DevExitLat = 0;
}

static void composite_test_bos_capabilities(
	const usb_function_driver*const*drivers,unsigned count
){
	static const usb_speed speeds[]={USB_SPEED_FULL,USB_SPEED_HIGH};
	usb_ep ep0={.maxpacket=64};
	usb_gadget gadget={.ep0=&ep0};
	static usb_composite_state state,no_os;
	uint8_t data[128];
	size_t length;
	unsigned types,caps;

	memzero(&state,sizeof(state));
	memzero(&no_os,sizeof(no_os));
	state.gadget=&gadget,no_os.gadget=&gadget;
	for(unsigned index=0;index<count;index++){
		usb_composite_state*target=drivers[index]->os?&state:&no_os;
		usb_function*function=&target->functions[target->function_count++];
		function->driver=drivers[index];
		function->gadget=&gadget;
		function->first_interface=(uint8_t)target->interface_count;
		target->interface_count+=drivers[index]->interface_count;
	}
	for(unsigned index=0;index<ARRAY_SIZE(speeds);index++){
		gadget.max_speed=speeds[index];
		gadget.lpm_capable=true;
		check(!usb_composite_copy_descriptor(
			      &state,USB_DT_BOS,0,0,data,sizeof(data),&length)&&
		      composite_bos_layout(data,length,&types,&caps)&&
		      types==((1U<<2)|(1U<<5))&&caps==2&&length==40&&
		      data[5]==7&&data[7]==2&&usb_get_le32(data+8)==0x06,
		      "advertise USB 2.0 LPM only when the gadget reports it");
		gadget.lpm_capable=false;
		check(!usb_composite_copy_descriptor(
			      &state,USB_DT_BOS,0,0,data,sizeof(data),&length)&&
		      composite_bos_layout(data,length,&types,&caps)&&
		      types==(1U<<5)&&caps==1&&length==33,
		      "omit the USB 2.0 extension when LPM is unsupported");
		check(usb_composite_copy_descriptor(
			      &no_os,USB_DT_BOS,0,0,data,sizeof(data),&length)==ENOTSUP,
		      "keep LPM alone from adding a USB 2.0 BOS to a slow gadget");
	}
	gadget.max_speed=USB_SPEED_SUPER;
	gadget.lpm_capable=true;
	check(!usb_composite_copy_descriptor(
		      &state,USB_DT_BOS,0,0,data,sizeof(data),&length)&&
	      composite_bos_layout(data,length,&types,&caps)&&
	      types==((1U<<2)|(1U<<3)|(1U<<5))&&caps==3&&length==50,
	      "combine LPM, SuperSpeed, and Microsoft capabilities in the BOS");
	const usb_gadget_ops config_ops = { .get_config_params = composite_test_config_params };

	gadget.ops = &config_ops;
	check(!usb_composite_copy_descriptor(
		      &state, USB_DT_BOS, 0, 0, data, sizeof(data), &length) &&
	      usb_get_le32(data + 8) == 0x211e && data[19] == 0 && !usb_get_le16(data + 20),
	      "publish controller BESL recommendations and disabled U1/U2 exit latencies");
	gadget.ops = NULL;
	gadget.lpm_capable=false;
	check(!usb_composite_copy_descriptor(
		      &state,USB_DT_BOS,0,0,data,sizeof(data),&length)&&
	      composite_bos_layout(data,length,&types,&caps)&&
		      types==((1U<<2)|(1U<<3)|(1U<<5))&&caps==3&&length==50&&
		      data[5]==7&&data[7]==2&&usb_get_le32(data+8)==0,
		      "keep a zero-attribute USB 2.0 extension without LPM");
}

static void composite_test_os_descriptors(
	const usb_function_driver *const *drivers,unsigned count
){
	static const uint8_t msos_uuid[]={
		0xdf,0x60,0xdd,0xd8,0x89,0x45,0xc7,0x4c,
		0x9c,0xd2,0x65,0x9d,0x9e,0x64,0x8a,0x9f,
	};
	usb_ep ep0={.maxpacket=64};
	usb_gadget gadget={
		.ep0=&ep0,
		.speed=USB_SPEED_HIGH,
		.max_speed=USB_SPEED_SUPER,
		.lpm_capable=true,
	};
	static usb_composite_state state;
	usb_ctrlrequest request;
	uint8_t data[512];
	size_t length,set_length=0,position;
	unsigned os_functions=0,caps,cap_offset,adb_interface=UINT_MAX;
	uint8_t vendor=0;
	bool uuid=false;

	memzero(&state,sizeof(state));
	state.gadget=&gadget;
	for(unsigned index=0;index<count;index++){
		state.functions[index].driver=drivers[index];
		state.functions[index].gadget=&gadget;
		state.functions[index].first_interface=(uint8_t)state.interface_count;
		state.interface_count+=drivers[index]->interface_count;
		state.function_count++;
		if(drivers[index]->os)os_functions++;
		if(!strcmp(drivers[index]->name,"adb"))
			adb_interface=state.functions[index].first_interface;
	}
	check(os_functions==3&&adb_interface<UINT8_MAX,
	      "tag ADB, NCM, and RNDIS with Microsoft OS descriptors");

	memzero(data,sizeof(data));
	check(!usb_composite_copy_descriptor(
		      &state,USB_DT_DEVICE,0,0,data,sizeof(data),&length)&&
	      usb_get_le16(data+2)>=0x0201,
	      "raise bcdUSB so a host accepts the BOS descriptor");
	check(!usb_composite_copy_descriptor(
		      &state,USB_DT_DEVICE_QUALIFIER,0,0,data,sizeof(data),&length)&&
	      usb_get_le16(data+2)>=0x0201,
	      "keep the device qualifier at the BOS-capable USB version");

	memzero(data,sizeof(data));
	check(!usb_composite_copy_descriptor(
		      &state,USB_DT_BOS,0,0,data,sizeof(data),&length),
	      "generate the composite BOS descriptor");
	caps=data[4];
	check(data[0]==5&&data[1]==USB_DT_BOS&&
	      (size_t)usb_get_le16(data+2)==length&&caps==3,
	      "size the BOS descriptor for extension, SuperSpeed, and platform capabilities");
	cap_offset=5;
	for(unsigned index=0;index<caps&&cap_offset+3<=length;index++){
		uint8_t cap_length=data[cap_offset];
		if(cap_length<3||cap_length>length-cap_offset)break;
		if(data[cap_offset+1]==USB_DT_DEVICE_CAPABILITY&&
		   data[cap_offset+2]==5&&cap_length==28){
			uuid=!memcmp(data+cap_offset+4,msos_uuid,sizeof(msos_uuid));
			vendor=data[cap_offset+26];
			set_length=usb_get_le16(data+cap_offset+24);
			check(usb_get_le32(data+cap_offset+20)==0x06030000&&
			      !data[cap_offset+27],
			      "advertise Windows 10 MS OS 2.0 platform capability");
		}
		cap_offset+=cap_length;
	}
	check(cap_offset==length&&uuid&&vendor&&set_length>18,
	      "advertise the MS OS 2.0 UUID, vendor code, and descriptor length");

	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_IN|USB_TYPE_VENDOR|USB_RECIP_DEVICE,
		.bRequest=vendor,
		.wIndex=usb_cpu_to_le16(0x07),
	};
	check(!usb_composite_vendor_request(
		      &state,&request,data,sizeof(data),&length)&&length==set_length,
	      "return the complete descriptor set for the MS OS 2.0 vendor request");
	check(usb_get_le16(data)==10&&usb_get_le16(data+2)==0&&
	      usb_get_le32(data+4)==0x06030000&&usb_get_le16(data+8)==length&&
	      usb_get_le16(data+10)==8&&usb_get_le16(data+12)==1&&
	      usb_get_le16(data+16)==length-10,
	      "encode valid MS OS 2.0 set and configuration subset headers");
	position=18;
	os_functions=0;
	for(unsigned index=0;index<state.function_count;index++){
		usb_function*function=&state.functions[index];
		const usb_os_descriptor*os=function->driver->os;
		size_t function_header,function_length,feature;
		if(!os)continue;
		os_functions++;
		function_header=usb_get_le16(data+position);
		function_length=usb_get_le16(data+position+6);
		feature=position+function_header;
		check(function_header==8&&function_length>=function_header&&
		      function_length<=length-position&&
		      usb_get_le16(data+position+2)==2&&
		      data[position+4]==function->first_interface&&!data[position+5]&&
		      usb_get_le16(data+position+6)==function_length,
		      "encode a valid MS OS 2.0 function subset header");
		if(os->compatible_id){
			check(usb_get_le16(data+feature)==20&&usb_get_le16(data+feature+2)==3&&
			      composite_os_id_equal(data+feature+4,os->compatible_id)&&
			      composite_os_id_equal(data+feature+12,os->sub_compatible_id),
			      "encode the function compatible and sub-compatible IDs");
			feature+=20;
		}
		if(os->interface_guid){
			size_t property_length=usb_get_le16(data+feature);
			check(property_length==132&&usb_get_le16(data+feature+2)==4&&
			      usb_get_le16(data+feature+4)==7&&
			      usb_get_le16(data+feature+6)==42&&
			      composite_os_utf16_equal(
				      data+feature+8,42,"DeviceInterfaceGUIDs",1)&&
			      usb_get_le16(data+feature+50)==80&&
			      composite_os_utf16_equal(
				      data+feature+52,80,os->interface_guid,2),
			      "encode DeviceInterfaceGUIDs as a REG_MULTI_SZ registry property");
			feature+=property_length;
		}
		check(feature==position+function_length,
		      "keep the MS OS 2.0 function subset length consistent");
		position+=function_length;
	}
	check(position==length&&os_functions==3,
	      "cover every tagged function exactly once in the MS OS 2.0 set");

	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_IN|USB_TYPE_VENDOR|USB_RECIP_DEVICE,
		.bRequest=vendor,
		.wIndex=usb_cpu_to_le16(0x04),
	};
	check(!usb_composite_vendor_request(
		      &state,&request,data,sizeof(data),&length)&&
	      length==16+24*os_functions&&
	      usb_get_le32(data)==length&&usb_get_le16(data+4)==0x0100&&
	      usb_get_le16(data+6)==4&&data[8]==os_functions,
	      "return the Microsoft OS 1.0 compatible ID set");
	position=16;
	for(unsigned index=0;index<state.function_count;index++){
		usb_function*function=&state.functions[index];
		const usb_os_descriptor*os=function->driver->os;
		if(!os)continue;
		check(data[position]==function->first_interface&&data[position+1]==1&&
		      composite_os_id_equal(data+position+2,os->compatible_id)&&
		      composite_os_id_equal(data+position+10,os->sub_compatible_id),
		      "map each Microsoft OS 1.0 compatible ID to its first interface");
		position+=24;
	}
	check(position==length,
	      "size the Microsoft OS 1.0 compatible ID set exactly");
	request.wValue=usb_cpu_to_le16(3);
	check(!usb_composite_vendor_request(
		      &state,&request,data,sizeof(data),&length)&&
	      length==16+24*os_functions&&data[8]==os_functions,
	      "accept an OS 1.0 interface selector with a zero page number");
	request.wValue=usb_cpu_to_le16(0x0100);
	check(usb_composite_vendor_request(
		      &state,&request,data,sizeof(data),&length)==ENOENT,
	      "reject a nonzero Microsoft OS 1.0 page number");

	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_IN|USB_TYPE_VENDOR|USB_RECIP_INTERFACE,
		.bRequest=vendor,
		.wValue=usb_cpu_to_le16((uint16_t)adb_interface),
		.wIndex=usb_cpu_to_le16(0x05),
	};
	check(!usb_composite_vendor_request(
		      &state,&request,data,sizeof(data),&length)&&length==146&&
	      usb_get_le32(data)==146&&usb_get_le16(data+4)==0x0100&&
	      usb_get_le16(data+6)==5&&usb_get_le16(data+8)==1&&
	      usb_get_le32(data+10)==136&&usb_get_le32(data+14)==7&&
	      usb_get_le16(data+18)==42&&
	      composite_os_utf16_equal(data+20,42,"DeviceInterfaceGUIDs",1)&&
	      usb_get_le32(data+62)==80&&
	      composite_os_utf16_equal(
		      data+66,80,"{F72FE0D4-CBCB-407D-8814-9ED673D0DD6B}",2),
	      "return the Microsoft OS 1.0 DeviceInterfaceGUIDs property");

	request.wValue=0;
	memzero(data,sizeof(data));
	check(!usb_composite_copy_descriptor(
		      &state,USB_DT_STRING,0xee,0,data,sizeof(data),&length)&&
	      length==18&&data[2]=='M'&&data[4]=='S'&&data[6]=='F'&&
	      data[8]=='T'&&data[10]=='1'&&data[12]=='0'&&data[14]=='0'&&
	      data[16]==vendor,
	      "expose the Microsoft OS 1.0 string signature and vendor code");

	request.bRequest=0x02;
	check(usb_composite_vendor_request(
		      &state,&request,data,sizeof(data),&length)==ENOTSUP,
	      "reject vendor requests with another vendor code");
	request.bRequest=vendor;
	request.wIndex=usb_cpu_to_le16(0x06);
	check(usb_composite_vendor_request(
		      &state,&request,data,sizeof(data),&length)==ENOENT,
	      "reject an unsupported Microsoft OS descriptor index");
	request.wIndex=usb_cpu_to_le16(0x07);
	request.bRequestType=USB_DIR_OUT|USB_TYPE_VENDOR|USB_RECIP_DEVICE;
	check(usb_composite_vendor_request(
		      &state,&request,data,sizeof(data),&length)==ENOTSUP,
	      "reject an OUT direction Microsoft OS vendor request");
	request.bRequestType=USB_DIR_IN|USB_TYPE_VENDOR|USB_RECIP_DEVICE;
	check(usb_composite_vendor_request(
		      &state,&request,data,8,&length)==ENOSPC,
	      "refuse to truncate the Microsoft OS descriptor set");
}

static void composite_test_setup_path(
	const usb_function_driver*const*drivers,unsigned count
){
	composite_setup_test_state setup;
	usb_gadget_driver driver;
	static usb_composite_state state,no_os,two_os;
	device parent;
	usb_ctrlrequest request;
	uint8_t bos[64];
	size_t length,bos_length=0,set_length=0;
	unsigned adb_interface=UINT_MAX;
	uint8_t vendor=0;
	int r;

	memzero(&setup,sizeof(setup));
	memzero(&driver,sizeof(driver));
	memzero(&state,sizeof(state));
	memzero(&no_os,sizeof(no_os));
	memzero(&two_os,sizeof(two_os));
	memzero(&parent,sizeof(parent));
	strlcpy(parent.id,"usb-composite-setup-selftest",sizeof(parent.id));
	setup.ep0.name="ep0";
	setup.ep0.ops=&composite_setup_ep_ops;
	setup.ep0.caps=(usb_ep_caps){
		.type_control=true,
		.dir_in=true,
		.dir_out=true,
	};
	setup.gadget.name="usb-composite-setup-selftest";
	setup.gadget.ops=&composite_setup_ops;
	setup.gadget.ep0=&setup.ep0;
	setup.gadget.max_speed=USB_SPEED_SUPER;
	setup.gadget.lpm_capable=true;
	setup.gadget.controller_data=&setup;
	state.gadget=&setup.gadget;
	no_os.gadget=&setup.gadget;
	for(unsigned index=0;index<count;index++){
		usb_composite_state*target=drivers[index]->os?&state:&no_os;
		usb_function*function=&target->functions[target->function_count++];
		function->driver=drivers[index];
		function->gadget=&setup.gadget;
		function->first_interface=(uint8_t)target->interface_count;
		target->interface_count+=drivers[index]->interface_count;
		if(!strcmp(drivers[index]->name,"adb"))
			adb_interface=function->first_interface;
	}
	check(!usb_composite_copy_descriptor(
		      &state,USB_DT_BOS,0,0,bos,sizeof(bos),&bos_length),
	      "build a setup-path BOS with the Microsoft platform capability");
	for(size_t position=5;position+3<=bos_length;){
		uint8_t cap_length=bos[position];
		if(cap_length<3||cap_length>bos_length-position)break;
		if(bos[position+2]==5){
			vendor=bos[position+26];
			set_length=usb_get_le16(bos+position+24);
		}
		position+=cap_length;
	}
	check(vendor&&set_length>18&&adb_interface<UINT8_MAX,
	      "expose the setup-path vendor code and ADB interface");

	driver=(usb_gadget_driver){
		.name="usb-composite-setup-selftest",
		.udc_name=setup.gadget.name,
		.max_speed=USB_SPEED_SUPER,
		.bind=composite_setup_bind,
		.unbind=composite_setup_unbind,
		.setup=usb_composite_setup,
	};
	r=usb_gadget_register_driver(&driver);
	check(r==0&&driver.registered,
	      "register the composite setup-path test driver");
	if(r)goto done;
	r=usb_add_gadget_udc(&parent,&setup.gadget);
	check(r==0&&setup.gadget.registered&&setup.gadget.driver==&driver,
	      "bind the composite setup-path test UDC");
	if(r)goto done;
	usb_gadget_set_state(&setup.gadget,USB_STATE_DEFAULT);
	if(!(state.control_request=usb_ep_alloc_request(&setup.ep0))){
		check(false,"allocate the composite setup-path EP0 request");
		goto done;
	}
	no_os.control_request=state.control_request;
	two_os.control_request=state.control_request;
	for(unsigned index=0;index<count;index++){
		usb_function*function;
		if(strcmp(drivers[index]->name,"adb")&&strcmp(drivers[index]->name,"rndis"))
			continue;
		function=&two_os.functions[two_os.function_count++];
		function->driver=drivers[index];
		function->gadget=&setup.gadget;
		function->first_interface=(uint8_t)two_os.interface_count;
		two_os.interface_count+=drivers[index]->interface_count;
	}

	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		.bRequest=USB_REQ_GET_DESCRIPTOR,
		.wValue=usb_cpu_to_le16(USB_DT_BOS<<8),
		.wLength=usb_cpu_to_le16((uint16_t)sizeof(bos)),
	};
	r=composite_setup_dispatch(&setup,&state,&request,&length);
	check(r==0&&setup.queued&&setup.queued->buf==state.control_buffer&&
	      length==bos_length&&state.control_buffer[1]==USB_DT_BOS,
	      "serve the BOS through EP0 before configuration");
	composite_setup_complete(&setup);

	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		.bRequest=USB_REQ_GET_DESCRIPTOR,
		.wValue=usb_cpu_to_le16((USB_DT_STRING<<8)|0xee),
		.wIndex=usb_cpu_to_le16(0x0409),
		.wLength=usb_cpu_to_le16(18),
	};
	r=composite_setup_dispatch(&setup,&state,&request,&length);
	check(r==0&&length==18&&state.control_buffer[2]=='M'&&
	      state.control_buffer[16]==vendor,
	      "serve the Microsoft OS string through EP0 before configuration");
	composite_setup_complete(&setup);

	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_IN|USB_TYPE_VENDOR|USB_RECIP_DEVICE,
		.bRequest=vendor,
		.wIndex=usb_cpu_to_le16(0x07),
		.wLength=usb_cpu_to_le16(10),
	};
	r=composite_setup_dispatch(&setup,&state,&request,&length);
	check(r==0&&length==10&&usb_get_le16(state.control_buffer)==10&&
	      usb_get_le16(state.control_buffer+2)==0&&
	      usb_get_le32(state.control_buffer+4)==0x06030000,
	      "return the Microsoft OS 2.0 header through the setup route");
	composite_setup_complete(&setup);
	request.wLength=usb_cpu_to_le16(4096);
	r=composite_setup_dispatch(&setup,&state,&request,&length);
	check(r==0&&length==set_length&&
	      usb_get_le16(state.control_buffer+8)==set_length,
	      "bound the full Microsoft OS 2.0 response to its descriptor length");
	composite_setup_complete(&setup);

	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_IN|USB_TYPE_VENDOR|USB_RECIP_DEVICE,
		.bRequest=vendor,
		.wValue=usb_cpu_to_le16(3),
		.wIndex=usb_cpu_to_le16(0x04),
		.wLength=usb_cpu_to_le16(16),
	};
	r=composite_setup_dispatch(&setup,&state,&request,&length);
	check(r==0&&length==16&&usb_get_le32(state.control_buffer)==
	      16U+24U*(unsigned)state.function_count,
	      "return the Microsoft OS 1.0 compatible-ID header through EP0");
	composite_setup_complete(&setup);
	request.wValue=usb_cpu_to_le16(0x0100);
	r=composite_setup_dispatch(&setup,&state,&request,&length);
	check(r==ENOENT&&!setup.queued&&!length,
	      "reject a nonzero Microsoft OS 1.0 page through EP0");

	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_IN|USB_TYPE_VENDOR|USB_RECIP_INTERFACE,
		.bRequest=vendor,
		.wValue=usb_cpu_to_le16((uint16_t)adb_interface),
		.wIndex=usb_cpu_to_le16(0x05),
		.wLength=usb_cpu_to_le16(10),
	};
	r=composite_setup_dispatch(&setup,&state,&request,&length);
	check(r==0&&length==10&&usb_get_le32(state.control_buffer)==146&&
	      usb_get_le16(state.control_buffer+8)==1,
	      "return the Microsoft OS 1.0 property header through EP0");
	composite_setup_complete(&setup);
	request.wLength=usb_cpu_to_le16(4096);
	r=composite_setup_dispatch(&setup,&state,&request,&length);
	check(r==0&&length==146&&usb_get_le32(state.control_buffer)==146,
	      "bound the Microsoft OS 1.0 property response through EP0");
	composite_setup_complete(&setup);

	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_OUT|USB_TYPE_VENDOR|USB_RECIP_DEVICE,
		.bRequest=vendor,
		.wIndex=usb_cpu_to_le16(0x07),
	};
	r=composite_setup_dispatch(&setup,&state,&request,&length);
	check(r==ENOTSUP&&!setup.queued&&!length,
	      "reject an OUT Microsoft OS request through the setup route");
	request.bRequestType=USB_DIR_IN|USB_TYPE_VENDOR|USB_RECIP_ENDPOINT;
	r=composite_setup_dispatch(&setup,&state,&request,&length);
	check(r==ENOTSUP&&!setup.queued&&!length,
	      "reject an endpoint-recipient Microsoft OS request through setup");

	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		.bRequest=USB_REQ_GET_DESCRIPTOR,
		.wValue=usb_cpu_to_le16(USB_DT_BOS<<8),
		.wLength=usb_cpu_to_le16((uint16_t)sizeof(bos)),
	};
	setup.gadget.max_speed=USB_SPEED_HIGH;
	r=composite_setup_dispatch(&setup,&no_os,&request,&length);
	check(r==ENOTSUP&&!setup.queued&&!length,
	      "omit a USB 2.0 BOS when no function requests OS descriptors");
	setup.gadget.max_speed=USB_SPEED_SUPER;
	request.wValue=usb_cpu_to_le16((USB_DT_STRING<<8)|0xee);
	request.wIndex=usb_cpu_to_le16(0x0409);
	request.wLength=usb_cpu_to_le16(18);
	r=composite_setup_dispatch(&setup,&no_os,&request,&length);
	check(r==EINVAL&&!setup.queued&&!length,
	      "omit the Microsoft OS string without OS-tagged functions");
	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_IN|USB_TYPE_VENDOR|USB_RECIP_DEVICE,
		.bRequest=vendor,
		.wIndex=usb_cpu_to_le16(0x07),
		.wLength=usb_cpu_to_le16(10),
	};
	r=composite_setup_dispatch(&setup,&no_os,&request,&length);
	check(r==ENOENT&&!setup.queued&&!length,
	      "reject Microsoft OS vendor requests without OS descriptors");
	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_IN|USB_TYPE_VENDOR|USB_RECIP_DEVICE,
		.bRequest=vendor,
		.wIndex=usb_cpu_to_le16(0x04),
		.wLength=usb_cpu_to_le16(255),
	};
	r=composite_setup_dispatch(&setup,&two_os,&request,&length);
	check(r==0&&length==64&&setup.queued&&setup.queued->zero,
	      "request a terminating ZLP for a 64-byte OS 1.0 response");
	composite_setup_complete(&setup);
	request.wLength=usb_cpu_to_le16(64);
	r=composite_setup_dispatch(&setup,&two_os,&request,&length);
	check(r==0&&length==64&&setup.queued&&!setup.queued->zero,
	      "do not request a ZLP when the host asks for exactly 64 bytes");
	composite_setup_complete(&setup);

done:
	composite_setup_complete(&setup);
	if(state.control_request)
		usb_ep_free_request(&setup.ep0,state.control_request);
	if(setup.gadget.registered)
		check(usb_del_gadget_udc(&setup.gadget)==0,
		      "remove the composite setup-path test UDC");
	if(driver.registered)
		check(usb_gadget_unregister_driver(&driver)==0,
		      "unregister the composite setup-path test driver");
}

void test_usb_composite_functions(void){
	bool found[ARRAY_SIZE(composite_expected)]={0};
	const usb_function_driver *drivers[ARRAY_SIZE(composite_expected)] = { 0 };
	unsigned first_interface=0,next_in=1,next_out=1,count=0;
	FOREACH_INITDATA(INITDATA_USB_FUNCTION,item){
		const usb_function_driver*driver=item.data->value;
		/* The largest default composition is the one with every function that can be in it. */
		if(driver&&driver->optional&&!driver->by_default)continue;
		int expected=composite_expected_index(driver?driver->name:NULL);
		check(expected>=0,"register only known USB composite functions");
		if(expected<0)continue;
		check(!found[expected],"register each USB composite function once");
		found[expected]=true;
		drivers[expected] = driver;
		check(
			driver->order==composite_expected[expected].order&&
			driver->interface_count==composite_expected[expected].interfaces&&
			driver->endpoint_count==composite_expected[expected].endpoints,
			"register a USB composite function with the expected resources"
		);
		check(composite_os_expectation(driver->os,(unsigned)expected),
		      "register the expected Microsoft OS descriptor for each function");
		composite_test_driver(driver,&first_interface,&next_in,&next_out);
		count++;
	}
	check(count == ARRAY_SIZE(composite_expected),
	      "register diagnostic, fastboot, CDC, RNDIS, and ADB functions");
	check(first_interface == 11U && next_in == 12U && next_out == 8U,
	      "fit every composite function in the DWC3 interface and endpoint budget");
	if (count == ARRAY_SIZE(composite_expected))
		composite_test_selection(drivers);
	if (count == ARRAY_SIZE(composite_expected))
		composite_test_bos_capabilities(drivers,count);
	if (count == ARRAY_SIZE(composite_expected))
		composite_test_adb_superspeed(drivers[composite_expected_index("adb")]);
	composite_test_power_budget();
	if (count == ARRAY_SIZE(composite_expected))
		composite_test_os_descriptors(drivers,count);
	if (count == ARRAY_SIZE(composite_expected))
		composite_test_setup_path(drivers,count);
}
