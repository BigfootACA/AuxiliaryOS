/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Awinic AW8693x LRA haptic drivers, described together as one device (HAPT). */

#include<kernel/soc/qcom/acpi.h>
#ifndef ACPI_DT_HOST
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#endif

#define AW8693X_HID "CLFN000B"
#define AW8693X_DEVICE "HAPT"
#define AW8693X_MAX_CHIPS 2
#define AW8693X_DEFAULT_SPEED 400000
#define AW8693X_MAX_DEPENDENCIES (3*AW8693X_MAX_CHIPS+1)

static const driver_acpi_ops aw8693x_acpi;

static void aw8693x_depend(const char**dependencies,size_t*count,const char*path){
	for(size_t i=0;i<*count;i++)if(!strcmp(dependencies[i],path))return;
	dependencies[(*count)++]=path;
}

static bool aw8693x_gpio(acpi_dt_context*context,int node,const char*property,uint16_t*pin,bool*active_low,const char**path){
	const uint32_t*cells=acpi_dt_gpio_cells(context->fdt,node,property,NULL);
	if(!cells)return false;
	int controller=acpi_dt_node_by_phandle(context->fdt,fdt32_to_cpu(cells[0]));
	uint32_t number=fdt32_to_cpu(cells[1]);
	if(controller<0||number>UINT16_MAX)return false;
	*path=acpi_namespace_lookup(&context->namespace,controller);
	if(!*path)return false;
	*pin=(uint16_t)number;
	if(active_low)*active_low=(fdt32_to_cpu(cells[2])&1)!=0;
	return true;
}

static bool aw8693x_irq(acpi_dt_context*context,int node,uint16_t*pin,uint16_t*flags,const char**path){
	const void*fdt=context->fdt;
	const uint32_t*cells;
	int controller,count;
	if(!fdt_getprop(fdt,node,"interrupts",NULL)&&!fdt_getprop(fdt,node,"interrupts-extended",NULL)){
		/* The legacy GPIO names only identify the active-low INT line. */
		*flags=AML_RD_GPIO_INT_EDGE|AML_RD_GPIO_INT_ACTIVE_LOW;
		return aw8693x_gpio(context,node,"irq-gpios",pin,NULL,path);
	}
	if(acpi_dt_interrupt_entry(fdt,node,0,&controller,&cells,&count)||count!=2||
		!fdt_getprop(fdt,controller,"gpio-controller",NULL)||fdt32_to_cpu(cells[0])>UINT16_MAX)return false;
	*path=acpi_namespace_lookup(&context->namespace,controller);
	if(!*path)return false;
	*pin=(uint16_t)fdt32_to_cpu(cells[0]);
	switch(fdt32_to_cpu(cells[1])&0xf){
		case 1:*flags=AML_RD_GPIO_INT_EDGE;break;
		case 2:*flags=AML_RD_GPIO_INT_EDGE|AML_RD_GPIO_INT_ACTIVE_LOW;break;
		case 3:*flags=AML_RD_GPIO_INT_EDGE|AML_RD_GPIO_INT_ACTIVE_BOTH;break;
		case 4:*flags=0;break;
		case 8:*flags=AML_RD_GPIO_INT_ACTIVE_LOW;break;
		default:return false;
	}
	return true;
}

static bool aw8693x_add_chip(
	aml_bytes*resources,aml_bytes*resets,aml_bytes*interrupts,acpi_dt_context*context,int node,
	const char**dependencies,size_t*depends,size_t index
){
	const char*bus_path,*reset_path,*irq_path;
	uint16_t reset_pin,irq_pin;
	bool reset_low;
	uint16_t irq_flags;
	uint64_t address,speed;
	const void*fdt=context->fdt;
	const char*name=fdt_get_name(fdt,node,NULL);
	int bus=acpi_dt_parent(fdt,node);
	bus_path=bus>=0?acpi_namespace_lookup(&context->namespace,bus):NULL;
	if(!bus_path||acpi_dt_get_integer(fdt,node,"reg",&address)||address>0x7f){
		acpi_dt_warn("%s has no published I2C bus",name);
		return false;
	}
	if(!aw8693x_gpio(context,node,"reset-gpios",&reset_pin,&reset_low,&reset_path)){
		acpi_dt_warn("%s has no usable reset GPIO",name);
		return false;
	}
	if(!aw8693x_irq(context,node,&irq_pin,&irq_flags,&irq_path)){
		acpi_dt_warn("%s has no usable interrupt GPIO",name);
		return false;
	}
	if(acpi_dt_get_integer(fdt,bus,"clock-frequency",&speed)||!speed||speed>UINT32_MAX)speed=AW8693X_DEFAULT_SPEED;
	aml_gen_rd_i2c(resources,(uint16_t)address,(uint32_t)speed,bus_path);
	aml_gen_rd_gpio_io(resets,reset_pin,reset_low,reset_path);
	aml_gen_rd_gpio_int(
		interrupts,irq_pin,irq_flags,AML_RD_GPIO_PULL_UP,irq_path,NULL,0
	);
	aw8693x_depend(dependencies,depends,bus_path);
	aw8693x_depend(dependencies,depends,reset_path);
	aw8693x_depend(dependencies,depends,irq_path);
	acpi_dt_info(
		"haptic %u at 0x%llx on %s, reset %u, interrupt %u",(unsigned)index,(unsigned long long)address,bus_path,
		(unsigned)reset_pin,(unsigned)irq_pin
	);
	return true;
}

static void aw8693x_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	aml_bytes device,resources,resets,interrupts;
	const char*dependencies[AW8693X_MAX_DEPENDENCIES];
	size_t count=0,depends=0;
	bool complete=true;
	const void*fdt=context->fdt;
	if(!claimed)return;
	aml_bytes_init(&resources);
	aml_bytes_init(&resets);
	aml_bytes_init(&interrupts);
	for(
		int node=acpi_dt_next_owned(context,&aw8693x_acpi,-1);node>=0&&complete;
		node=acpi_dt_next_owned(context,&aw8693x_acpi,node)
	){
		if(!acpi_dt_is_enabled(fdt,node))continue;
		if(count>=AW8693X_MAX_CHIPS){
			acpi_dt_warn(
				"%s is past the %u haptic drivers %s holds",
				fdt_get_name(fdt,node,NULL),AW8693X_MAX_CHIPS,AW8693X_DEVICE
			);
			complete=false;
		}else{
			complete=aw8693x_add_chip(&resources,&resets,&interrupts,context,node,dependencies,&depends,count);
			if(complete)count++;
		}
	}
	if(!complete||!count){
		if(!complete)acpi_dt_warn("%s is not published",AW8693X_DEVICE);
		aml_bytes_free(&interrupts);
		aml_bytes_free(&resets);
		aml_bytes_free(&resources);
		return;
	}
	aml_bytes_append_bytes(&resources,&resets);
	aml_bytes_append_bytes(&resources,&interrupts);
	aml_bytes_free(&interrupts);
	aml_bytes_free(&resets);
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",AW8693X_HID);
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",0x0f);
	aw8693x_depend(dependencies,&depends,DSDT_FIRMWARE_PATH);
	dsdt_add_dependencies(&device,dependencies,depends);
	aml_gen_current_resources(&device,&resources);
	aml_gen_device(scope,AW8693X_DEVICE,&device);
	acpi_dt_info("%s is %s with %u haptic drivers",AW8693X_DEVICE,AW8693X_HID,(unsigned)count);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

static const driver_acpi_ops aw8693x_acpi={
	.dt_order=ACPI_DT_AW8693X,
	.dt_end=aw8693x_end,
};

static of_match aw8693x_matches[]={
	{"awinic,haptic_hv_l",NULL},{"awinic,haptic_hv_r",NULL},{NULL,NULL},
};

ACPI_DRIVER_HOST(aw8693x_acpi,aw8693x_matches,true);
#ifndef ACPI_DT_HOST
static driver aw8693x_driver={
	.id="awinic-aw8693x",
	.name="Awinic AW8693x Haptic Drivers",
	.of=aw8693x_matches,
	.acpi=&aw8693x_acpi,
	.features={.describe_only=true},
};
REGISTER_DRIVER(aw8693x_driver);
#endif
