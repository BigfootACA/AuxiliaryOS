/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Nanosic 803 keyboard-dock controller (N803) and its laptop/slate indicator. */

#include<kernel/soc/qcom/acpi.h>
extern const driver_acpi_ops nanosic_acpi;

#define NANOSIC_HID "CLFN0002"
#define NANOSIC_DEFAULT_SPEED 100000
#define NANOSIC_DT_IRQ_RISING 1
#define NANOSIC_DT_IRQ_FALLING 2
#define NANOSIC_DT_IRQ_BOTH 3
#define NANOSIC_DT_IRQ_LOW 8

#define NANOSIC_CONVERTIBLE_DEVICE "CONV"
#define NANOSIC_CONVERTIBLE_HID "ID9001"
#define NANOSIC_CONVERTIBLE_CID "PNP0C60"

static const char*const nanosic_supplies[]={"dvdd-supply","vdd-supply"};
static const char*const nanosic_gpios[]={"reset-gpios","sleep-gpios","wakeup-gpios"};
/* The vendor binding's names for the same lines. */
static const char*const nanosic_vendor_gpios[]={"reset_pin","sleep_pin","status_pin"};

static const char*nanosic_gpio_controller(acpi_dt_context*context,const uint32_t*cells,uint32_t*pin,uint32_t*flags){
	int controller=acpi_dt_node_by_phandle(context->fdt,fdt32_to_cpu(cells[0]));
	if(controller<0)return NULL;
	*pin=fdt32_to_cpu(cells[1]);
	*flags=fdt32_to_cpu(cells[2]);
	if(*pin>UINT16_MAX)return NULL;
	return acpi_namespace_lookup(&context->namespace,controller);
}

static bool nanosic_add_gpio(
	aml_bytes*resources,acpi_dt_context*context,int node,const char*property,const char*vendor,const char**controller_path
){
	uint32_t pin,flags;
	const uint32_t*cells=acpi_dt_gpio_cells(context->fdt,node,property,vendor);
	if(!cells)return false;
	*controller_path=nanosic_gpio_controller(context,cells,&pin,&flags);
	if(!*controller_path)return false;
	aml_gen_rd_gpio_io(resources,(uint16_t)pin,(flags&1)!=0,*controller_path);
	return true;
}

static bool nanosic_add_interrupt(aml_bytes*resources,acpi_dt_context*context,int node,const char*gpio_path){
	uint32_t pin,type;
	uint16_t flags;
	int length;
	const uint32_t*cells=fdt_getprop(context->fdt,node,"interrupts-extended",&length);
	const char*controller_path;
	if(cells&&length==(int)(3*sizeof(uint32_t)))controller_path=nanosic_gpio_controller(context,cells,&pin,&type);
	/* The vendor binding names the data line as a GPIO, rising as its driver requests it. */
	else if((cells=acpi_dt_gpio_cells(context->fdt,node,"irq-gpios","irq_pin"))){
		controller_path=nanosic_gpio_controller(context,cells,&pin,&type);
		type=NANOSIC_DT_IRQ_RISING;
	}else return false;
	if(!controller_path||strcmp(controller_path,gpio_path))return false;
	switch(type){
		case NANOSIC_DT_IRQ_RISING:flags=AML_RD_GPIO_INT_EDGE;break;
		case NANOSIC_DT_IRQ_FALLING:flags=AML_RD_GPIO_INT_EDGE|AML_RD_GPIO_INT_ACTIVE_LOW;break;
		case NANOSIC_DT_IRQ_BOTH:flags=AML_RD_GPIO_INT_EDGE|AML_RD_GPIO_INT_ACTIVE_BOTH;break;
		case NANOSIC_DT_IRQ_LOW:flags=AML_RD_GPIO_INT_ACTIVE_LOW;break;
		default:flags=0;break;
	}
	aml_gen_rd_gpio_int(resources,(uint16_t)pin,flags,0,controller_path,NULL,0);
	return true;
}

static void nanosic_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	aml_bytes device,resources;
	const char*bus_path,*gpio_path=NULL,*dependencies[4];
	uint64_t address,speed;
	const void*fdt=context->fdt;
	if(!claimed)return;
	int node=acpi_dt_next_owned(context,&nanosic_acpi,-1);
	if(node<0)return;
	int bus=acpi_dt_parent(fdt,node);
	bus_path=bus>=0?acpi_namespace_lookup(&context->namespace,bus):NULL;
	if(!bus_path||acpi_dt_get_integer(fdt,node,"reg",&address)||address>0x7f){
		acpi_dt_warn("%s has no published I2C bus",fdt_get_name(fdt,node,NULL));
		return;
	}
	if(acpi_dt_get_integer(fdt,bus,"clock-frequency",&speed)||!speed)speed=NANOSIC_DEFAULT_SPEED;
	aml_bytes_init(&resources);
	aml_gen_rd_i2c(&resources,(uint16_t)address,(uint32_t)speed,bus_path);
	for(size_t gpio=0;gpio<ARRAY_SIZE(nanosic_gpios);gpio++)
		if(!nanosic_add_gpio(&resources,context,node,nanosic_gpios[gpio],nanosic_vendor_gpios[gpio],&gpio_path)){
			acpi_dt_warn("%s lacks %s",fdt_get_name(fdt,node,NULL),nanosic_gpios[gpio]);
			aml_bytes_free(&resources);
			return;
		}
	if(!nanosic_add_interrupt(&resources,context,node,gpio_path)){
		acpi_dt_warn("%s has no GPIO interrupt on %s",fdt_get_name(fdt,node,NULL),gpio_path);
		aml_bytes_free(&resources);
		return;
	}
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",NANOSIC_HID);
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",0x0f);
	dependencies[0]=bus_path;
	dependencies[1]=gpio_path;
	dependencies[2]=SPMI_REGISTER_READ_DEVICE;
	dependencies[3]=DSDT_FIRMWARE_PATH;
	dsdt_add_dependencies(&device,dependencies,ARRAY_SIZE(dependencies));
	dsdt_add_supply_ready(&device,fdt,node,nanosic_supplies,ARRAY_SIZE(nanosic_supplies));
	aml_gen_current_resources(&device,&resources);
	dsdt_add_tree_path(&device,fdt,node);
	aml_gen_device(scope,DSDT_NANOSIC_DEVICE,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,DSDT_NANOSIC_DEVICE);
	acpi_dt_info("%s is %s at 0x%llx on %s",DSDT_NANOSIC_DEVICE,NANOSIC_HID,(unsigned long long)address,bus_path);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);

	/* The indicator has no GPIO: the keyboard driver sees attach state from the
	 * controller and injects it through the inbox laptop/slate interface. */
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",NANOSIC_CONVERTIBLE_HID);
	aml_gen_name_string8(&device,"_CID",NANOSIC_CONVERTIBLE_CID);
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",0x0f);
	aml_gen_device(scope,NANOSIC_CONVERTIBLE_DEVICE,&device);
	acpi_dt_info("%s is the laptop/slate indicator",NANOSIC_CONVERTIBLE_DEVICE);
	aml_bytes_free(&device);
}

const driver_acpi_ops nanosic_acpi={
	.dt_order=ACPI_DT_NANOSIC,
	.dt_end=nanosic_end,
};
