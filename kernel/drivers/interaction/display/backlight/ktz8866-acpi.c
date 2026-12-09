/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Kinetic KTZ8866 backlight driver pair (BKLT): the leader and its optional follower. */

#include<kernel/soc/qcom/acpi.h>

#define KTZ8866_HID "CLFN0006"
#define KTZ8866_DEVICE "BKLT"
#define KTZ8866_DEFAULT_SPEED 400000

extern const driver_acpi_ops ktz8866_acpi;

static const char*ktz8866_add_bus(aml_bytes*resources,acpi_dt_context*context,int node){
	uint64_t address,speed;
	int bus=acpi_dt_parent(context->fdt,node);
	const char*bus_path=bus>=0?acpi_namespace_lookup(&context->namespace,bus):NULL;
	if(!bus_path||acpi_dt_get_integer(context->fdt,node,"reg",&address)||address>0x7f)return NULL;
	if(acpi_dt_get_integer(context->fdt,bus,"clock-frequency",&speed)||!speed)speed=KTZ8866_DEFAULT_SPEED;
	aml_gen_rd_i2c(resources,(uint16_t)address,(uint32_t)speed,bus_path);
	return bus_path;
}

/* Upstream marks a follower; the vendor binding numbers the chips, 0 owning the backlight. */
static bool ktz8866_is_follower(const void*fdt,int node){
	uint64_t id;
	if(fdt_getprop(fdt,node,"kinetic,follower-mode",NULL))return true;
	return !acpi_dt_get_integer(fdt,node,"ktz8866,id",&id)&&id;
}

/* Upstream links the follower; the vendor binding leaves the other enabled chip to follow. */
static int ktz8866_follower(acpi_dt_context*context,int node){
	const void*fdt=context->fdt;
	int length,follower;
	const uint32_t*cells=fdt_getprop(fdt,node,"kinetic,follower",&length);
	if(cells&&length==(int)sizeof(uint32_t)){
		follower=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(cells[0]));
		return follower>=0&&acpi_dt_is_enabled(fdt,follower)?follower:-1;
	}
	if(!fdt_getprop(fdt,node,"ktz8866,id",NULL))return -1;
	for(follower=acpi_dt_next_owned(context,&ktz8866_acpi,-1);follower>=0;
		follower=acpi_dt_next_owned(context,&ktz8866_acpi,follower))
		if(follower!=node&&acpi_dt_is_enabled(fdt,follower)&&ktz8866_is_follower(fdt,follower))return follower;
	return -1;
}

static void ktz8866_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	aml_bytes device,resources;
	const char*primary_bus,*follower_bus=NULL,*gpio_path=NULL,*dependencies[4];
	const uint32_t*cells;
	int follower;
	size_t count;
	const void*fdt=context->fdt;
	if(!claimed)return;
	int node=acpi_dt_next_owned(context,&ktz8866_acpi,-1);
	while(node>=0&&(!acpi_dt_is_enabled(fdt,node)||ktz8866_is_follower(fdt,node)||
		(context->services.absent&&context->services.absent(context->services.context,node))))
		node=acpi_dt_next_owned(context,&ktz8866_acpi,node);
	if(node<0)return;
	follower=ktz8866_follower(context,node);
	aml_bytes_init(&resources);
	primary_bus=ktz8866_add_bus(&resources,context,node);
	if(!primary_bus){
		acpi_dt_warn("%s cannot be described; skipped",fdt_get_name(fdt,node,NULL));
		aml_bytes_free(&resources);
		return;
	}
	if(follower>=0)follower_bus=ktz8866_add_bus(&resources,context,follower);
	cells=acpi_dt_gpio_cells(fdt,node,"enable-gpios","ktz8866,hwen-gpio");
	if(cells){
		int controller=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(cells[0]));
		uint32_t pin=fdt32_to_cpu(cells[1]);
		gpio_path=controller>=0?acpi_namespace_lookup(&context->namespace,controller):NULL;
		if(gpio_path&&pin<=UINT16_MAX)aml_gen_rd_gpio_io(&resources,(uint16_t)pin,false,gpio_path);
		else gpio_path=NULL;
	}
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",KTZ8866_HID);
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",0x0f);
	count=0;
	dependencies[count++]=primary_bus;
	if(follower_bus)dependencies[count++]=follower_bus;
	if(gpio_path)dependencies[count++]=gpio_path;
	dependencies[count++]=DSDT_FIRMWARE_PATH;
	dsdt_add_dependencies(&device,dependencies,count);
	aml_gen_current_resources(&device,&resources);
	aml_gen_device(scope,KTZ8866_DEVICE,&device);
	acpi_dt_info(
		"%s is %s on %s%s%s",KTZ8866_DEVICE,KTZ8866_HID,primary_bus,follower_bus?" and ":"",follower_bus?follower_bus:""
	);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

const driver_acpi_ops ktz8866_acpi={
	.dt_order=ACPI_DT_KTZ8866,
	.dt_end=ktz8866_end,
};
