/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* A lid switch on a TLMM pin (LID0), read straight from the pin's IN_OUT register. */

#include"../acpi-dt.h"

#define LID_DEVICE_NAME "LID0"
#define LID_PATH "\\_SB.LID0"
#define LID_HID "PNP0C0D"
#define LID_REGION "LIDR"
#define LID_FIELD "LIDI"
#define LID_INPUT_TYPE_SW 5
#define LID_CODE_SW_LID 0
#define LID_TLMM_COMPATIBLE "tlmm"
#define LID_PIN_STRIDE 0x1000
#define LID_IN_OUT_OFFSET 0x4
#define LID_IN_OUT_SIZE 4
#define LID_INPUT_BIT 0x1
#define LID_STATUS_CHANGE 0x80
#define LID_ACTIVE_LOW 0x1
#define LID_NULL_NAME 0x00

static void lid_add_method(aml_bytes*device,bool active_low){
	aml_bytes body,field,bit,null,masked,closed,zero;
	aml_bytes_init(&body);
	aml_bytes_init(&field);
	aml_bytes_init(&bit);
	aml_bytes_init(&null);
	aml_bytes_init(&masked);
	aml_bytes_init(&closed);
	aml_bytes_init(&zero);
	aml_gen_name_ref(&field,LID_FIELD);
	aml_gen_integer(&bit,LID_INPUT_BIT);
	aml_bytes_append_byte(&null,LID_NULL_NAME);
	aml_gen_integer(&zero,0);
	aml_gen_and(&masked,&field,&bit,&null);
	if(active_low)aml_gen_return(&body,&masked);
	else{
		aml_gen_equal(&closed,&masked,&zero);
		aml_gen_return(&body,&closed);
	}
	aml_gen_method(device,"_LID",0,false,&body);
	aml_bytes_free(&zero);
	aml_bytes_free(&closed);
	aml_bytes_free(&masked);
	aml_bytes_free(&null);
	aml_bytes_free(&bit);
	aml_bytes_free(&field);
	aml_bytes_free(&body);
}

static void lid_add_event(aml_bytes*scope,const char*controller,uint16_t pin){
	aml_bytes body,resources,then,arg,line,predicate,lid,status,check;
	aml_bytes_init(&check);
	aml_bytes_init(&body);
	aml_bytes_init(&resources);
	aml_bytes_init(&then);
	aml_bytes_init(&arg);
	aml_bytes_init(&line);
	aml_bytes_init(&predicate);
	aml_bytes_init(&lid);
	aml_bytes_init(&status);
	aml_gen_rd_gpio_int(
		&resources,pin,AML_RD_GPIO_INT_EDGE|AML_RD_GPIO_INT_ACTIVE_BOTH|AML_RD_GPIO_INT_WAKE,
		AML_RD_GPIO_PULL_UP,controller,NULL,0
	);
	aml_gen_name_resources(&body,"_AEI",&resources);
	aml_gen_arg(&arg,0);
	aml_gen_integer(&line,pin);
	aml_gen_equal(&predicate,&arg,&line);
	aml_gen_name_ref(&lid,LID_PATH);
	aml_gen_integer(&status,LID_STATUS_CHANGE);
	aml_gen_notify(&then,&lid,&status);
	aml_gen_if_else(&check,&predicate,&then,NULL);
	aml_gen_method(&body,"_EVT",1,true,&check);
	aml_gen_scope(scope,controller,&body);
	aml_bytes_free(&check);
	aml_bytes_free(&status);
	aml_bytes_free(&lid);
	aml_bytes_free(&predicate);
	aml_bytes_free(&line);
	aml_bytes_free(&arg);
	aml_bytes_free(&then);
	aml_bytes_free(&resources);
	aml_bytes_free(&body);
}

static bool lid_add_switch(aml_bytes*scope,acpi_dt_context*context,int node){
	aml_bytes device;
	aml_field_entry entry;
	const uint32_t*cells;
	const char*controller;
	const void*fdt=context->fdt;
	uint64_t base,size;
	uint32_t pin,flags;
	int length,tlmm;
	cells=fdt_getprop(fdt,node,"gpios",&length);
	if(!cells||length<(int)(3*sizeof(uint32_t)))return false;
	tlmm=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(cells[0]));
	pin=fdt32_to_cpu(cells[1]);
	flags=fdt32_to_cpu(cells[2]);
	if(tlmm<0||!acpi_dt_compatible_contains(fdt,tlmm,LID_TLMM_COMPATIBLE)||pin>UINT16_MAX)return false;
	controller=acpi_namespace_lookup(&context->namespace,tlmm);
	if(!controller||acpi_dt_get_reg(fdt,tlmm,0,&base,&size))return false;
	if((uint64_t)pin*LID_PIN_STRIDE+LID_IN_OUT_OFFSET+LID_IN_OUT_SIZE>size)return false;
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",LID_HID);
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_operation_region(&device,LID_REGION,0,base+(uint64_t)pin*LID_PIN_STRIDE+LID_IN_OUT_OFFSET,LID_IN_OUT_SIZE);
	entry.name=LID_FIELD;
	entry.byte_offset=0;
	aml_gen_field(&device,LID_REGION,&entry,1);
	lid_add_method(&device,(flags&LID_ACTIVE_LOW)!=0);
	dsdt_add_tree_path(&device,fdt,node);
	aml_gen_device(scope,LID_DEVICE_NAME,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,LID_DEVICE_NAME);
	aml_bytes_free(&device);
	lid_add_event(scope,controller,(uint16_t)pin);
	acpi_dt_info("%s on %s pin %u (%s)",LID_DEVICE_NAME,controller,(unsigned)pin,fdt_get_name(fdt,node,NULL));
	return true;
}

static bool lid_published;

static void lid_begin(aml_bytes*scope,acpi_dt_context*context){
	lid_published=false;
}

/* The first lid switch found, whichever key or hall node carries it. */
static void lid_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	const void*fdt=context->fdt;
	uint64_t type,code;
	int child;
	if(lid_published)return;
	fdt_for_each_subnode(child,fdt,node){
		if(
			!acpi_dt_is_enabled(fdt,child)||
			acpi_dt_get_integer(fdt,child,"linux,input-type",&type)||type!=LID_INPUT_TYPE_SW||
			acpi_dt_get_integer(fdt,child,"linux,code",&code)||code!=LID_CODE_SW_LID
		)continue;
		if(lid_add_switch(scope,context,child)){
			acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,LID_DEVICE_NAME);
			lid_published=true;
		}else acpi_dt_warn(
			"%s is not on a published TLMM pin; %s not published",fdt_get_name(fdt,child,NULL),LID_DEVICE_NAME
		);
		return;
	}
}

/* A vendor hall node describes its switches as gpio-keys children do. */
static const char*const lid_compatible[]={"gpio-keys","xiaomi-hall",NULL};

const acpi_dt_driver acpi_dt_driver_lid={
	.name="lid",
	.compatible=lid_compatible,
	.begin=lid_begin,
	.add=lid_add,
};
