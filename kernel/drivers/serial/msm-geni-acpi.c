/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* GENI UARTs: the debug console (UARD) and the other QUP UARTs (UARn). */

#include<kernel/soc/qcom/acpi.h>
#include<kernel/core/of.h>
#include<stdio.h>

#define SERIAL_TYPE_GENI_7_372MHZ 0x13
#define SERIAL_FALLBACK_COMPATIBLE "qcom,geni-debug-uart"
#define SERIAL_FIRST_PORT_ALIAS "serial0"

static const struct{
	const char*compatible;
	uint16_t type;
}serial_kinds[]={
	{"qcom,geni-debug-uart",SERIAL_TYPE_GENI_7_372MHZ},
	{"qcom,geni-uart",SERIAL_TYPE_GENI_7_372MHZ},
};

static bool serial_kind(const void*fdt,int node,uint16_t*type){
	if(node<0)return false;
	for(size_t i=0;i<ARRAY_SIZE(serial_kinds);i++)if(acpi_dt_is_compatible(fdt,node,serial_kinds[i].compatible)){
		*type=serial_kinds[i].type;
		return true;
	}
	return false;
}

static int geni_find_console(const void*fdt,acpi_dt_console*console){
	const char*options;
	uint16_t type;
	int node=acpi_dt_stdout_node(fdt,&options);
	if(!serial_kind(fdt,node,&type)){
		if(node>=0)acpi_dt_warn("stdout-path names %s, which is not a known serial port",fdt_get_name(fdt,node,NULL));
		options=NULL;
		node=acpi_dt_node_by_alias(fdt,SERIAL_FIRST_PORT_ALIAS);
		if(!serial_kind(fdt,node,&type)){
			node=acpi_dt_find_compatible(fdt,SERIAL_FALLBACK_COMPATIBLE);
			if(!serial_kind(fdt,node,&type))return ENOENT;
		}
	}
	memset(console,0,sizeof(*console));
	int error=acpi_dt_get_reg(fdt,node,0,&console->base,&console->size);
	if(error){
		acpi_dt_error("%s has no reg",fdt_get_name(fdt,node,NULL));
		return error;
	}
	console->node=node;
	console->options=options;
	console->type=type;
	console->has_interrupt=!acpi_dt_get_interrupt(fdt,node,0,&console->gsi,NULL);
	acpi_dt_info(
		"%s, type 0x%02x, 0x%llx size 0x%llx, GSIV %u",fdt_get_name(fdt,node,NULL),console->type,
		(unsigned long long)console->base,(unsigned long long)console->size,console->gsi
	);
	return 0;
}

#define UART_DEVICE_NAME "UARD"
#define UART_HID "QCOM1A16"
#define UART_SUB_SOURCE "\\_SB.PSUB"
#define UART_WRAPPER_NAME "QUP0"
#define UART_WRAPPER_COMPATIBLE "qcom,geni-se-qup"

#define QUP_UART_COMPATIBLE "qcom,geni-uart"
#define QUP_UART_PART "sm8750"
#define QUP_UART_HID "QCOMF18B"
#define QUP_UART_SE_PER_QUP 8
#define QUP_UART_SE_STRIDE 0x4000
#define QUP_UART_4WIRE_PINS 4
#define QUP_UART_STA_PRESENT 0x0f

/*
 * The wrapper is published only when the tree puts the port inside one and
 * the whole of it can be described; a port on its own keeps the flat shape.
 */
static bool uart_add_wrapper(aml_bytes*scope,acpi_dt_context*context,int parent,const aml_bytes*port,char*path){
	aml_bytes device,resources;
	if(parent<0||!acpi_dt_compatible_contains(context->fdt,parent,UART_WRAPPER_COMPATIBLE))return false;
	aml_bytes_init(&resources);
	if(dsdt_add_register_span(&resources,context->fdt,parent)){
		aml_bytes_free(&resources);
		return false;
	}
	aml_bytes_init(&device);
	dsdt_add_tree_hardware_id(&device,context);
	dsdt_add_coherency(&device,context->fdt,parent);
	dsdt_add_tree_only_status(&device);
	aml_gen_current_resources(&device,&resources);
	dsdt_add_device_properties(&device,context->fdt,parent);
	dsdt_add_tree_path(&device,context->fdt,parent);
	aml_gen_device(&device,UART_DEVICE_NAME,port);
	aml_gen_device(scope,UART_WRAPPER_NAME,&device);
	acpi_namespace_record(&context->namespace,parent,DSDT_SYSTEM_BUS,UART_WRAPPER_NAME);
	snprintf(path,ACPI_NAMESPACE_PATH_MAX,"%s.%s",DSDT_SYSTEM_BUS,UART_WRAPPER_NAME);
	acpi_dt_info("%s wraps %s (%s)",UART_WRAPPER_NAME,UART_DEVICE_NAME,fdt_get_name(context->fdt,parent,NULL));
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
	return true;
}

/* A sibling with a GPI channel anchors the engine numbering by its offset. */
static bool qup_uart_engine(const void*fdt,int node,size_t*block,size_t*engine){
	uint64_t base;
	int sibling;
	if(acpi_dt_get_reg(fdt,node,0,&base,NULL))return false;
	int parent=acpi_dt_parent(fdt,node);
	if(parent<0)return false;
	fdt_for_each_subnode(sibling,fdt,parent){
		uint64_t sibling_base;
		uint32_t sibling_engine;
		int length;
		const uint32_t*dmas=fdt_getprop(fdt,sibling,"dmas",&length);
		if(!gpi_dma_engine(fdt,dmas,length,block,&sibling_engine)||acpi_dt_get_reg(fdt,sibling,0,&sibling_base,NULL))continue;
		int64_t offset=(int64_t)base-(int64_t)sibling_base;
		if(offset%QUP_UART_SE_STRIDE)continue;
		offset=(int64_t)sibling_engine+offset/QUP_UART_SE_STRIDE;
		if(offset<0||offset>=QUP_UART_SE_PER_QUP)continue;
		*engine=(size_t)offset;
		return true;
	}
	return false;
}

static size_t count_strings(const char*pins,int length){
	size_t count=0;
	for(int used=0;used<length;used+=(int)strlen(pins+used)+1)count++;
	return count;
}

static size_t qup_uart_pin_count(const void*fdt,int node){
	int length,pins_length,group;
	size_t count=0;
	const uint32_t*states=fdt_getprop(fdt,node,"pinctrl-0",&length);
	if(!states||length<=0)return 0;
	for(size_t i=0;i<(size_t)length/sizeof(uint32_t);i++){
		int state=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(states[i]));
		if(state<0)continue;
		const char*pins=fdt_getprop(fdt,state,"pins",&pins_length);
		if(pins){
			count+=count_strings(pins,pins_length);
			continue;
		}
		fdt_for_each_subnode(group,fdt,state){
			pins=fdt_getprop(fdt,group,"pins",&pins_length);
			if(pins)count+=count_strings(pins,pins_length);
		}
	}
	return count;
}

static void qup_uart_add(aml_bytes*scope,acpi_dt_context*context,int node){
	aml_bytes device,resources;
	char name[5],text[24];
	size_t block,engine;
	if(!acpi_dt_compatible_contains(context->fdt,of_path_offset(context->fdt,"/"),QUP_UART_PART))return;
	if(!qup_uart_engine(context->fdt,node,&block,&engine)){
		acpi_dt_warn("%s has no serial engine number; not published",fdt_get_name(context->fdt,node,NULL));
		return;
	}
	size_t uid=(block-1)*QUP_UART_SE_PER_QUP+engine+1;
	if(!dsdt_device_name(name,"UAR","UR",uid))return;
	aml_bytes_init(&resources);
	if(dsdt_add_dt_resources(&resources,context->fdt,node)){
		aml_bytes_free(&resources);
		return;
	}
	bool four_wire=qup_uart_pin_count(context->fdt,node)>=QUP_UART_4WIRE_PINS;
	snprintf(text,sizeof(text),"QUP_%u_SE_%u%s",(unsigned)block,(unsigned)engine,four_wire?"_4W":"");
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",QUP_UART_HID);
	aml_gen_name_integer(&device,"_UID",uid);
	aml_gen_name_integer(&device,"_STA",QUP_UART_STA_PRESENT);
	dsdt_add_coherency(&device,context->fdt,node);
	dsdt_add_device_properties(&device,context->fdt,node);
	aml_gen_current_resources(&device,&resources);
	aml_gen_name_unicode(&device,"_STR",text);
	aml_gen_device(scope,name,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,name);
	acpi_dt_info("%s is %s (%s)",name,text,fdt_get_name(context->fdt,node,NULL));
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

static void uart_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	aml_bytes device,resources;
	char path[ACPI_NAMESPACE_PATH_MAX];
	const acpi_dt_console*console=&context->console;
	bool is_console=context->has_console&&node==console->node;
	if(!is_console&&acpi_dt_is_compatible(context->fdt,node,QUP_UART_COMPATIBLE)){
		qup_uart_add(scope,context,node);
		return;
	}
	if(!is_console)return;
	if(!console->has_interrupt){
		acpi_dt_warn("the console declares no interrupt");
		return;
	}
	if(console->base>UINT32_MAX||console->size>UINT32_MAX){
		acpi_dt_error(
			"0x%llx+0x%llx does not fit a 32-bit descriptor",
			(unsigned long long)console->base,(unsigned long long)console->size
		);
		return;
	}
	uint32_t gsi=console->gsi;
	path[0]=0;
	aml_bytes_init(&resources);
	aml_gen_rd_memory32_fixed(&resources,true,(uint32_t)console->base,(uint32_t)console->size);
	aml_gen_rd_interrupt(&resources,AML_RD_INT_CONSUMER,&gsi,1);
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",UART_HID);
	aml_gen_alias(&device,UART_SUB_SOURCE,"_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	dsdt_add_coherency(&device,context->fdt,console->node);
	aml_gen_current_resources(&device,&resources);
	dsdt_add_tree_compatible_id(&device);
	dsdt_add_device_properties(&device,context->fdt,console->node);
	dsdt_add_tree_path(&device,context->fdt,console->node);
	/* Its driver reads the hardware version from the wrapper, its parent device. */
	int parent=acpi_dt_parent(context->fdt,console->node);
	if(uart_add_wrapper(scope,context,parent,&device,path))
		acpi_namespace_record(&context->namespace,console->node,path,UART_DEVICE_NAME);
	else{
		aml_gen_device(scope,UART_DEVICE_NAME,&device);
		acpi_namespace_record(&context->namespace,console->node,DSDT_SYSTEM_BUS,UART_DEVICE_NAME);
	}
	acpi_dt_info(
		"%s at 0x%llx size 0x%llx, GSIV %u",UART_DEVICE_NAME,
		(unsigned long long)console->base,(unsigned long long)console->size,gsi
	);
	aml_bytes_free(&resources);
	aml_bytes_free(&device);
}

static void uart_end(aml_bytes*scope,acpi_dt_context*context,size_t count){
	acpi_dt_dbg2_port port;
	const acpi_dt_console*console=&context->console;
	if(!context->has_console)return;
	memset(&port,0,sizeof(port));
	port.type=DBG2_PORT_SERIAL;
	port.subtype=console->type;
	port.windows=1;
	port.base[0]=console->base;
	port.size[0]=(uint32_t)console->size;
	port.name=acpi_namespace_lookup(&context->namespace,console->node);
	if(!port.name)port.name=DBG2_NO_NAMESPACE_OBJECT;
	acpi_dt_dbg2_record(&context->dbg2,&port);
}


#ifndef ACPI_DT_HOST
static int uart_objects(acpi_dt_context*context,acpi_description_builder*builder,acpi_object_kind kind){
	acpi_dt_line line;
	if(kind!=ACPI_OBJECT_UART||!context->has_console||!context->console.has_interrupt)return 0;
	acpi_object_description object={.kind=ACPI_OBJECT_UART,.uid=0,.name="UARD"};
	object.uart.type=ACPI_SERIAL_GENI;
	object.uart.width=ACPI_SERIAL_32BIT;
	object.uart.base=context->console.base;
	object.uart.size=context->console.size;
	object.uart.gsi=context->console.gsi;
	object.uart.console=true;
	if(acpi_dt_parse_line(context->console.options,&line))object.uart.baud=line.baud;
	acpi_object_token token;
	return acpi_description_add(builder,&object,&token);
}
#endif

const driver_acpi_ops msm_geni_acpi={
	.dt_order=ACPI_DT_UART,
	#ifndef ACPI_DT_HOST
	.dt_objects=uart_objects,
	#endif
	.dt_console=geni_find_console,
	.dt_describe=uart_add,
	.dt_end=uart_end,
};
