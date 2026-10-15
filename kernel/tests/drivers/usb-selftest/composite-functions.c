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
}composite_function_expectation;

static const composite_function_expectation composite_expected[]={
	{"diagnostic",10,1,2},
	{"cdc-acm",20,2,3},
	{"cdc-ecm",30,2,3},
	{"cdc-ncm",40,2,3},
	{ "rndis", 45, 2, 3 },
	{"adb",50,1,2},
};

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
	static const char *const invalid[] = {
		"diagnostic,diagnostic", "unknown", "diagnostic,", ",diagnostic", "diagnostic,,adb",
	};
	static const int errors[] = { EEXIST, ENOENT, EINVAL, EINVAL, EINVAL };
	unsigned int count = ARRAY_SIZE(drivers);

	memcpy(drivers, all, sizeof(drivers));
	check(!usb_composite_select_drivers(NULL, drivers, &count) &&
	      count == ARRAY_SIZE(drivers) && !memcmp(drivers, all, sizeof(drivers)),
	      "absent function selection preserves the complete composition");
	check(!usb_composite_select_drivers("cdc-ncm,diagnostic", drivers, &count) &&
	      count == 2 && drivers[0] == all[0] && drivers[1] == all[3],
	      "explicit selection preserves registered function order");
	count = ARRAY_SIZE(drivers);
	memcpy(drivers, all, sizeof(drivers));
	check(!usb_composite_select_drivers("diagnostic", drivers, &count) &&
	      count == 1 && drivers[0] == all[0], "select a single diagnostic function");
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

void test_usb_composite_functions(void){
	bool found[ARRAY_SIZE(composite_expected)]={0};
	const usb_function_driver *drivers[ARRAY_SIZE(composite_expected)] = { 0 };
	unsigned first_interface=0,next_in=1,next_out=1,count=0;
	FOREACH_INITDATA(INITDATA_USB_FUNCTION,item){
		const usb_function_driver*driver=item.data->value;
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
		composite_test_driver(driver,&first_interface,&next_in,&next_out);
		count++;
	}
	check(count == ARRAY_SIZE(composite_expected),
	      "register diagnostic, CDC ACM, CDC ECM, CDC NCM, RNDIS, and ADB functions");
	check(first_interface == 10U && next_in == 11U && next_out == 7U,
	      "fit every composite function in the DWC3 interface and endpoint budget");
	if (count == ARRAY_SIZE(composite_expected))
		composite_test_selection(drivers);
}
