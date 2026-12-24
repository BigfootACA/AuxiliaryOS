/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* FocalTech I2C touchscreens (FTS0, FTS1), one device per controller. */

#include<kernel/soc/qcom/acpi.h>
extern const driver_acpi_ops focaltech_acpi;

#define FOCALTECH_HID "CLFN000F"
#define FOCALTECH_DEFAULT_SPEED 400000
/* TSOR: how the controller's axes map onto the panel's. */
#define FOCALTECH_INVERT_X (1U<<1)
#define FOCALTECH_INVERT_Y (1U<<2)

/* In the order they are raised, after the reset line. */
static const char*const focaltech_supplies[]={"vcc_i2c-supply","vdd-supply"};

static bool focaltech_gpio(aml_bytes*resources,acpi_dt_context*context,const uint32_t*cells,const char**path){
	int controller=cells?acpi_dt_node_by_phandle(context->fdt,fdt32_to_cpu(cells[0])):-1;
	const char*owner=controller>=0?acpi_namespace_lookup(&context->namespace,controller):NULL;
	if(!owner||fdt32_to_cpu(cells[1])>UINT16_MAX||(*path&&strcmp(*path,owner)))return false;
	*path=owner;
	aml_gen_rd_gpio_io(resources,(uint16_t)fdt32_to_cpu(cells[1]),(fdt32_to_cpu(cells[2])&1)!=0,owner);
	return true;
}

/* The controller pulses its line low per report, whatever trigger the vendor tree's cell names. */
static bool focaltech_interrupt(aml_bytes*resources,acpi_dt_context*context,int node,const char**path){
	int controller,count;
	const uint32_t*cells;
	if(acpi_dt_interrupt_entry(context->fdt,node,0,&controller,&cells,&count)||count!=2||
		!fdt_getprop(context->fdt,controller,"gpio-controller",NULL)||fdt32_to_cpu(cells[0])>UINT16_MAX)return false;
	*path=acpi_namespace_lookup(&context->namespace,controller);
	if(!*path)return false;
	aml_gen_rd_gpio_int(
		resources,(uint16_t)fdt32_to_cpu(cells[0]),AML_RD_GPIO_INT_EDGE|AML_RD_GPIO_INT_ACTIVE_LOW,
		AML_RD_GPIO_PULL_UP,*path,NULL,0
	);
	return true;
}

/* Supplies a GPIO switches belong to the driver's power sequence; the first that is not ends the list. */
static void focaltech_add_supplies(aml_bytes*resources,acpi_dt_context*context,int node,const char**path){
	const void*fdt=context->fdt;
	for(size_t i=0;i<ARRAY_SIZE(focaltech_supplies);i++){
		uint64_t phandle;
		int regulator=acpi_dt_get_integer(fdt,node,focaltech_supplies[i],&phandle)?-1:
			acpi_dt_node_by_phandle(fdt,(uint32_t)phandle);
		if(regulator<0||!focaltech_gpio(resources,context,acpi_dt_gpio_cells(fdt,regulator,"gpio","gpios"),path)){
			acpi_dt_info("%s: %s has no GPIO switch",fdt_get_name(fdt,node,NULL),focaltech_supplies[i]);
			return;
		}
	}
}

static void focaltech_add_geometry(aml_bytes*device,const void*fdt,int node){
	uint64_t width,height,panel;
	uint32_t orientation=0;
	int length;
	const uint32_t*coords=fdt_getprop(fdt,node,"focaltech,display-coords",&length);
	if(coords&&length==(int)(4*sizeof(*coords))){
		dsdt_add_integer_method(device,"TSRX",fdt32_to_cpu(coords[2]));
		dsdt_add_integer_method(device,"TSRY",fdt32_to_cpu(coords[3]));
	}else acpi_dt_warn("%s has no display-coords; TSRX and TSRY are not published",fdt_get_name(fdt,node,NULL));
	int target=acpi_dt_get_integer(fdt,node,"panel",&panel)?-1:acpi_dt_node_by_phandle(fdt,(uint32_t)panel);
	if(acpi_dt_panel_size(fdt,target,&width,&height)){
		dsdt_add_integer_method(device,"PWMM",width);
		dsdt_add_integer_method(device,"PHMM",height);
	}else acpi_dt_warn("%s has no panel size; PWMM and PHMM are not published",fdt_get_name(fdt,node,NULL));
	/* Measured against the vendor's events: swap-x mirrors the X axis, it does not exchange the two. */
	if(!acpi_dt_get_integer(fdt,node,"focaltech,swap-x",&width)&&width)orientation|=FOCALTECH_INVERT_X;
	if(!acpi_dt_get_integer(fdt,node,"focaltech,swap-y",&height)&&height)orientation|=FOCALTECH_INVERT_Y;
	dsdt_add_integer_method(device,"TSOR",orientation);
}

/* The vendor compatible does not say which bus the part is on. */
static bool focaltech_on_i2c(const void*fdt,int bus){
	return bus>=0&&(acpi_dt_is_compatible(fdt,bus,"qcom,geni-i2c")||acpi_dt_is_compatible(fdt,bus,"qcom,geni-i2c-master-hub"));
}

static void focaltech_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	const void*fdt=context->fdt;
	int bus=acpi_dt_parent(fdt,node);
	const char*bus_path=!focaltech_on_i2c(fdt,bus)?NULL:acpi_namespace_lookup(&context->namespace,bus),*gpio_path=NULL;
	const char*label=fdt_get_name(fdt,node,NULL);
	aml_bytes device,resources;
	uint64_t address,speed;
	char name[5];
	if(!bus_path||acpi_dt_get_integer(fdt,node,"reg",&address)||address>0x7f||!dsdt_device_name(name,"FTS","FT",index)){
		acpi_dt_warn("%s has no published I2C bus",label);
		return;
	}
	if(acpi_dt_get_integer(fdt,bus,"clock-frequency",&speed)||!speed||speed>UINT32_MAX)speed=FOCALTECH_DEFAULT_SPEED;
	aml_bytes_init(&resources);
	aml_gen_rd_i2c(&resources,(uint16_t)address,(uint32_t)speed,bus_path);
	if(!focaltech_interrupt(&resources,context,node,&gpio_path)||
		!focaltech_gpio(&resources,context,acpi_dt_gpio_cells(fdt,node,"reset-gpios","focaltech,reset-gpio"),&gpio_path)){
		acpi_dt_warn("%s has no usable interrupt or reset GPIO",label);
		aml_bytes_free(&resources);
		return;
	}
	focaltech_add_supplies(&resources,context,node,&gpio_path);
	const char*dependencies[]={bus_path,gpio_path,DSDT_FIRMWARE_PATH};
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",FOCALTECH_HID);
	aml_gen_name_integer(&device,"_UID",index);
	aml_gen_name_integer(&device,"_STA",0x0f);
	dsdt_add_dependencies(&device,dependencies,ARRAY_SIZE(dependencies));
	aml_gen_current_resources(&device,&resources);
	focaltech_add_geometry(&device,fdt,node);
	dsdt_add_tree_path(&device,fdt,node);
	aml_gen_device(scope,name,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,name);
	acpi_dt_info("%s is %s at 0x%02x on %s",name,FOCALTECH_HID,(unsigned)address,bus_path);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

/* The vendor bindings this describes; a second panel's controller adds "_sec". */
static const of_match focaltech_nodes[]={{"focaltech,fts_ts",NULL},{"focaltech,fts_ts_sec",NULL},{NULL,NULL}};

/* After the walk, so that a GPIO controller later in the tree has its path. */
static void focaltech_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	size_t index=0;
	if(!claimed)return;
	for(int node=acpi_dt_next_owned(context,&focaltech_acpi,-1);node>=0;node=acpi_dt_next_owned(context,&focaltech_acpi,node))
		for(const of_match*match=focaltech_nodes;match->compatible;match++)
			if(acpi_dt_is_compatible(context->fdt,node,match->compatible)){
				focaltech_add(scope,context,node,index++);
				break;
			}
}

const driver_acpi_ops focaltech_acpi={
	.dt_order=ACPI_DT_FOCALTECH,
	.dt_end=focaltech_end,
};

ACPI_DRIVER_HOST(focaltech_acpi,focaltech_nodes,false);
