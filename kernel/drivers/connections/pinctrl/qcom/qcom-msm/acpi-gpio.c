/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* TLMM pin controller (GIO0). */

#include<kernel/firmware/acpi-dt.h>
#include"acpi.h"

#define GPIO_DEVICE_NAME "GIO0"
/*
 * "QCOMFFEB" is what an inbox GPIO driver binds to, and offering it as a
 * compatible id starts the controller, but the machine then resets silently
 * later in boot. Until that is understood, an undriven controller is the
 * lesser harm.
 */
#define GPIO_HID "QCOM0E0C"
#define GPIO_STA_PRESENT 0x0F
#define GPIO_PINS_PER_BANK 64
#define GPIO_RANGE_CELLS 4
#define GPIO_MAX_RESERVED 64
#define GPIO_VENDOR_RESERVED "qcom,gpios-reserved"

/* The vendor binding gives no gpio-ranges; the SoC's pin table knows the count. */
static uint32_t gpio_count_pins(const void*fdt,int node){
	int length;
	uint32_t pins=0;
	const fdt32_t*cells=fdt_getprop(fdt,node,"gpio-ranges",&length);
	if(!cells||length<=0)return acpi_pin_count(fdt,node);
	size_t entries=(size_t)length/(sizeof(fdt32_t)*GPIO_RANGE_CELLS);
	for(size_t entry=0;entry<entries;entry++){
		uint32_t end=fdt32_to_cpu(cells[entry*GPIO_RANGE_CELLS+1])+fdt32_to_cpu(cells[entry*GPIO_RANGE_CELLS+3]);
		if(end>pins)pins=end;
	}
	return pins;
}

static int gpio_add_resources(aml_bytes*resources,const void*fdt,int node,uint32_t pins){
	uint32_t gsiv;
	int error=dsdt_add_registers(resources,fdt,node);
	if(error)return error;
	if(acpi_dt_get_interrupt(fdt,node,0,&gsiv,NULL))return ENOENT;
	/* One shared summary interrupt per bank of 64 pins. */
	size_t banks=pins/GPIO_PINS_PER_BANK+1;
	for(size_t bank=0;bank<banks;bank++)aml_gen_rd_interrupt(resources,AML_RD_INT_CONSUMER|AML_RD_INT_SHARED,&gsiv,1);
	return 0;
}

/* The vendor binding lists reserved pins one by one; upstream gives (first, count) ranges. */
static bool gpio_add_vendor_reserved(aml_bytes*property,const void*fdt,int node){
	aml_bytes members,package,pair;
	uint32_t pins[GPIO_MAX_RESERVED];
	size_t count=0,ranges=0;
	int length;
	const fdt32_t*cells=fdt_getprop(fdt,node,GPIO_VENDOR_RESERVED,&length);
	if(!cells||length<(int)sizeof(*cells))return false;
	for(size_t i=0;i<(size_t)length/sizeof(*cells)&&count<GPIO_MAX_RESERVED;i++){
		size_t at=count++;
		pins[at]=fdt32_to_cpu(cells[i]);
		for(;at>0&&pins[at-1]>pins[at];at--){
			uint32_t swap=pins[at];
			pins[at]=pins[at-1];
			pins[at-1]=swap;
		}
	}
	aml_bytes_init(&members);
	for(size_t first=0,last;first<count;first=last+1){
		for(last=first;last+1<count&&pins[last+1]<=pins[last]+1;last++);
		aml_gen_integer(&members,pins[first]);
		aml_gen_integer(&members,pins[last]-pins[first]+1);
		ranges++;
	}
	aml_bytes_init(&package);
	aml_gen_package(&package,ranges*2,&members);
	aml_bytes_free(&members);
	aml_bytes_init(&pair);
	aml_gen_string(&pair,"gpio-reserved-ranges");
	aml_bytes_append_bytes(&pair,&package);
	aml_bytes_free(&package);
	aml_gen_package(property,2,&pair);
	aml_bytes_free(&pair);
	return true;
}

static void gpio_add_info(aml_bytes*device,uint32_t pins){
	aml_bytes value,body;
	uint8_t info[2];
	info[0]=(uint8_t)(pins&0xFF);
	info[1]=(uint8_t)((pins>>8)&0xFF);
	aml_bytes_init(&value);
	aml_gen_buffer(&value,info,sizeof(info));
	aml_bytes_init(&body);
	aml_gen_return(&body,&value);
	aml_gen_method(device,"OFNI",0,false,&body);
	aml_bytes_free(&body);
	aml_bytes_free(&value);
}

static void gpio_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	aml_bytes device,resources,property;
	const void*fdt=context->fdt;
	size_t properties=0;
	uint32_t pins;
	int error;
	if(!acpi_dt_compatible_contains(fdt,node,"tlmm"))return;
	if(index)return;
	pins=gpio_count_pins(fdt,node);
	aml_bytes_init(&resources);
	if(pins)error=gpio_add_resources(&resources,fdt,node,pins);
	else error=dsdt_add_dt_resources(&resources,fdt,node);
	if(error){
		acpi_dt_error("%s cannot be described; not published",fdt_get_name(fdt,node,NULL));
		aml_bytes_free(&resources);
		return;
	}
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(fdt,GPIO_HID).text);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	dsdt_add_coherency(&device,fdt,node);
	aml_gen_name_integer(&device,"_STA",GPIO_STA_PRESENT);
	aml_gen_current_resources(&device,&resources);
	if(pins)gpio_add_info(&device,pins);
	/*
	 * Reserved pins belong to another master and touching their registers is
	 * a bus violation that stops the SoC, so the list travels with the device.
	 */
	aml_bytes_init(&property);
	if(dsdt_add_cells_property(&property,fdt,node,"gpio-reserved-ranges")||gpio_add_vendor_reserved(&property,fdt,node))properties++;
	dsdt_add_tree_compatible_id(&device);
	dsdt_add_device_properties_ex(&device,fdt,node,&property,properties);
	dsdt_add_tree_path(&device,fdt,node);
	aml_gen_device(scope,GPIO_DEVICE_NAME,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,GPIO_DEVICE_NAME);
	acpi_dt_info("%s is %s (%s)",GPIO_DEVICE_NAME,dsdt_soc_hid(fdt,GPIO_HID).text,fdt_get_name(fdt,node,NULL));
	aml_bytes_free(&device);
	aml_bytes_free(&property);
	aml_bytes_free(&resources);
}


extern const driver_acpi_ops qcom_pinctrl_acpi;

const driver_acpi_ops qcom_gpio_acpi={
	.dt_order=ACPI_DT_GPIO,
	.dt_describe=gpio_add,
	.dt_next=&qcom_pinctrl_acpi,
};
