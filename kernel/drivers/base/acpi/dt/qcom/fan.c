/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* A GPIO-switched fan (FAN0) with its power resource (FANP). */

#include"../acpi-dt.h"
#include<stdio.h>

#define FAN_DEVICE_NAME "FAN0"
#define FAN_HID "PNP0C0B"
#define FAN_POWER_NAME "FANP"
#define FAN_REGION_NAME "FANR"
#define FAN_REGION_SPACE 0x08
#define FAN_FIELD_NAME "FANS"
#define FAN_READY_NAME "FANA"
#define FAN_STATE_NAME "FSTA"
#define FAN_PWM_PROPERTY "pwms"
#define FAN_GPIOS_PROPERTY "gpios"
#define FAN_PWM_GPIO "pwm-gpio"
#define FAN_GPIO_CELLS 3
#define FAN_GPIO_ACTIVE_LOW 0x1
#define FAN_PATH_MAX 64

typedef struct fan_paths{
	char ready[FAN_PATH_MAX];
	char field[FAN_PATH_MAX];
	char state[FAN_PATH_MAX];
	char power[FAN_PATH_MAX];
	uint64_t on;
	uint64_t off;
}fan_paths;

static void fan_store(aml_bytes*body,const aml_bytes*source,const char*target){
	aml_bytes destination;
	aml_bytes_init(&destination);
	aml_gen_name_ref(&destination,target);
	aml_gen_store(body,source,&destination);
	aml_bytes_free(&destination);
}

static void fan_store_integer(aml_bytes*body,uint64_t value,const char*target){
	aml_bytes source;
	aml_bytes_init(&source);
	aml_gen_integer(&source,value);
	fan_store(body,&source,target);
	aml_bytes_free(&source);
}

static void fan_drive(aml_bytes*body,const fan_paths*paths,uint64_t level){
	aml_bytes predicate,then;
	aml_bytes_init(&predicate);
	aml_gen_name_ref(&predicate,paths->ready);
	aml_bytes_init(&then);
	fan_store_integer(&then,level,paths->field);
	aml_gen_if_else(body,&predicate,&then,NULL);
	aml_bytes_free(&then);
	aml_bytes_free(&predicate);
}

static void fan_switch(aml_bytes*power,const char*method,const fan_paths*paths,uint64_t state,uint64_t level){
	aml_bytes body;
	aml_bytes_init(&body);
	fan_store_integer(&body,state,paths->state);
	fan_drive(&body,paths,level);
	aml_gen_method(power,method,0,true,&body);
	aml_bytes_free(&body);
}

/* Once the GPIO region is usable, drive the pin to the state the power resource last chose. */
static void fan_add_register(aml_bytes*controller,const fan_paths*paths){
	aml_bytes body,inner,predicate,left,right,then,otherwise,source;
	aml_bytes_init(&inner);
	aml_bytes_init(&source);
	aml_gen_arg(&source,1);
	fan_store(&inner,&source,paths->ready);
	aml_bytes_free(&source);
	aml_bytes_init(&then);
	fan_store_integer(&then,paths->on,paths->field);
	aml_bytes_init(&otherwise);
	fan_store_integer(&otherwise,paths->off,paths->field);
	aml_bytes_init(&predicate);
	aml_gen_name_ref(&predicate,paths->state);
	aml_bytes_init(&body);
	aml_gen_if_else(&body,&predicate,&then,&otherwise);
	aml_bytes_free(&predicate);
	aml_bytes_free(&then);
	aml_bytes_free(&otherwise);
	aml_bytes_init(&predicate);
	aml_gen_name_ref(&predicate,paths->ready);
	aml_gen_if_else(&inner,&predicate,&body,NULL);
	aml_bytes_free(&predicate);
	aml_bytes_free(&body);
	aml_bytes_init(&left);
	aml_gen_arg(&left,0);
	aml_bytes_init(&right);
	aml_gen_integer(&right,FAN_REGION_SPACE);
	aml_bytes_init(&predicate);
	aml_gen_equal(&predicate,&left,&right);
	aml_bytes_free(&left);
	aml_bytes_free(&right);
	aml_bytes_init(&body);
	aml_gen_if_else(&body,&predicate,&inner,NULL);
	aml_bytes_free(&predicate);
	aml_bytes_free(&inner);
	aml_gen_method(controller,"_REG",2,true,&body);
	aml_bytes_free(&body);
}

static void fan_add_controller(aml_bytes*scope,const char*controller_path,uint16_t pin,bool active_low,const fan_paths*paths){
	aml_bytes controller,connection;
	aml_bytes_init(&controller);
	aml_gen_operation_region(&controller,FAN_REGION_NAME,FAN_REGION_SPACE,0,1);
	aml_bytes_init(&connection);
	aml_gen_rd_gpio_io(&connection,pin,active_low,controller_path);
	aml_gen_connection_field(
		&controller,FAN_REGION_NAME,AML_FIELD_ACCESS_BYTE,&connection,
		AML_FIELD_ACCESS_NONE,0,0,FAN_FIELD_NAME,1
	);
	aml_bytes_free(&connection);
	aml_gen_name_integer(&controller,FAN_READY_NAME,0);
	fan_add_register(&controller,paths);
	aml_gen_scope(scope,controller_path,&controller);
	aml_bytes_free(&controller);
}

static void fan_add_power(aml_bytes*scope,const fan_paths*paths){
	aml_bytes power,body,value;
	aml_bytes_init(&power);
	aml_gen_name_integer(&power,FAN_STATE_NAME,0);
	aml_bytes_init(&value);
	aml_gen_name_ref(&value,FAN_STATE_NAME);
	aml_bytes_init(&body);
	aml_gen_return(&body,&value);
	aml_bytes_free(&value);
	aml_gen_method(&power,"_STA",0,false,&body);
	aml_bytes_free(&body);
	fan_switch(&power,"_ON",paths,1,paths->on);
	fan_switch(&power,"_OFF",paths,0,paths->off);
	aml_gen_power_resource(scope,FAN_POWER_NAME,0,0,&power);
	aml_bytes_free(&power);
}

static void fan_add_device(aml_bytes*scope,const fan_paths*paths){
	aml_bytes device,elements,value;
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",FAN_HID);
	aml_gen_name_integer(&device,"_UID",0);
	aml_bytes_init(&elements);
	aml_gen_name_ref(&elements,paths->power);
	aml_bytes_init(&value);
	aml_gen_package(&value,1,&elements);
	aml_gen_name_bytes(&device,"_PR0",&value);
	aml_bytes_free(&value);
	aml_bytes_free(&elements);
	aml_gen_device(scope,FAN_DEVICE_NAME,&device);
	aml_bytes_free(&device);
}

static void fan_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	const void*fdt=context->fdt;
	const uint32_t*cell;
	const char*controller_path;
	int length,pwm,controller;
	uint32_t pin,flags;
	fan_paths paths;
	if(index){
		acpi_dt_error("only one fan is published; %s skipped",fdt_get_name(fdt,node,NULL));
		return;
	}
	cell=fdt_getprop(fdt,node,FAN_PWM_PROPERTY,&length);
	if(!cell||length<(int)sizeof(uint32_t)){
		acpi_dt_error("%s has no %s",fdt_get_name(fdt,node,NULL),FAN_PWM_PROPERTY);
		return;
	}
	pwm=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(cell[0]));
	if(pwm<0||!acpi_dt_is_enabled(fdt,pwm)||!acpi_dt_is_compatible(fdt,pwm,FAN_PWM_GPIO)){
		acpi_dt_error("%s is not driven by an enabled %s",fdt_get_name(fdt,node,NULL),FAN_PWM_GPIO);
		return;
	}
	cell=fdt_getprop(fdt,pwm,FAN_GPIOS_PROPERTY,&length);
	if(!cell||length<(int)(FAN_GPIO_CELLS*sizeof(uint32_t))){
		acpi_dt_error("%s has no usable %s",fdt_get_name(fdt,pwm,NULL),FAN_GPIOS_PROPERTY);
		return;
	}
	controller=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(cell[0]));
	pin=fdt32_to_cpu(cell[1]);
	flags=fdt32_to_cpu(cell[2]);
	controller_path=controller>=0?acpi_namespace_lookup(&context->namespace,controller):NULL;
	if(!controller_path||pin>UINT16_MAX){
		acpi_dt_error("the GPIO controller of %s is not in the namespace",fdt_get_name(fdt,pwm,NULL));
		return;
	}
	memset(&paths,0,sizeof(paths));
	snprintf(paths.ready,sizeof(paths.ready),"%s.%s",controller_path,FAN_READY_NAME);
	snprintf(paths.field,sizeof(paths.field),"%s.%s",controller_path,FAN_FIELD_NAME);
	snprintf(paths.power,sizeof(paths.power),"%s.%s",DSDT_SYSTEM_BUS,FAN_POWER_NAME);
	snprintf(paths.state,sizeof(paths.state),"%s.%s.%s",DSDT_SYSTEM_BUS,FAN_POWER_NAME,FAN_STATE_NAME);
	paths.on=flags&FAN_GPIO_ACTIVE_LOW?0:1;
	paths.off=flags&FAN_GPIO_ACTIVE_LOW?1:0;
	fan_add_controller(scope,controller_path,(uint16_t)pin,(flags&FAN_GPIO_ACTIVE_LOW)!=0,&paths);
	fan_add_power(scope,&paths);
	fan_add_device(scope,&paths);
	acpi_dt_info(
		"%s is %s on %s pin %u%s (%s)",
		FAN_DEVICE_NAME,FAN_HID,controller_path,(unsigned)pin,
		flags&FAN_GPIO_ACTIVE_LOW?" active-low":"",fdt_get_name(fdt,node,NULL)
	);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,FAN_DEVICE_NAME);
}

static const char*const fan_compatible[]={"pwm-fan",NULL};

const acpi_dt_driver acpi_dt_driver_fan={
	.name="FAN",
	.compatible=fan_compatible,
	.add=fan_add,
};
