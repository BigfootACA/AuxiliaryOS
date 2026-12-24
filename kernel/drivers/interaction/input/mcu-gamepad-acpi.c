/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Gamepad microcontroller on a UART (GPAD), from a live serdev child or from
 * the one the machine description hangs on the port.
 */

#include<kernel/soc/qcom/acpi.h>
extern const driver_acpi_ops mcu_gamepad_acpi;

#define GAMEPAD_COMPATIBLE "auxiliaryos,uart-gamepad-mcu"
#define GAMEPAD_HID "CLFN000E"
#define GAMEPAD_DEVICE "GPAD"
#define GAMEPAD_DEFAULT_SPEED 115200
#define GAMEPAD_FIFO_SIZE 0x20

/* In the order they are raised: the level shifter's supply, then the controller's. */
static const char*const gamepad_gpios[]={"uart_power_gpio","mcu_power_gpio"};

static void gamepad_publish(aml_bytes*scope,acpi_dt_context*context,int uart,int power,uint32_t speed){
	const void*fdt=context->fdt;
	const char*path=acpi_namespace_lookup(&context->namespace,uart),*gpio=NULL;
	const char*dependencies[3];
	size_t count=0;
	aml_bytes device,resources;
	if(!path||(context->has_console&&context->console.node==uart)){
		acpi_dt_warn("%s is %s; %s not published",fdt_get_name(fdt,uart,NULL),path?"the console":"not published",GAMEPAD_DEVICE);
		return;
	}
	aml_bytes_init(&resources);
	aml_gen_rd_uart(&resources,speed,AML_RD_UART_STOP_ONE|AML_RD_UART_DATA_EIGHT,0,GAMEPAD_FIFO_SIZE,path);
	for(size_t i=0;i<ARRAY_SIZE(gamepad_gpios);i++){
		const uint32_t*cells=acpi_dt_gpio_cells(fdt,power,gamepad_gpios[i],NULL);
		int controller=cells?acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(cells[0])):-1;
		const char*owner=controller>=0?acpi_namespace_lookup(&context->namespace,controller):NULL;
		if(!owner||fdt32_to_cpu(cells[1])>UINT16_MAX||(gpio&&strcmp(gpio,owner))){
			acpi_dt_warn("%s has no usable %s; %s not published",fdt_get_name(fdt,power,NULL),gamepad_gpios[i],GAMEPAD_DEVICE);
			aml_bytes_free(&resources);
			return;
		}
		gpio=owner;
		aml_gen_rd_gpio_io(&resources,(uint16_t)fdt32_to_cpu(cells[1]),(fdt32_to_cpu(cells[2])&1)!=0,owner);
	}
	dependencies[count++]=path;
	dependencies[count++]=gpio;
	dependencies[count++]=DSDT_FIRMWARE_PATH;
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",GAMEPAD_HID);
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",0x0f);
	dsdt_add_dependencies(&device,dependencies,count);
	aml_gen_current_resources(&device,&resources);
	aml_gen_device(scope,GAMEPAD_DEVICE,&device);
	acpi_dt_info("%s is %s on %s at %u baud",GAMEPAD_DEVICE,GAMEPAD_HID,path,(unsigned)speed);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

static void gamepad_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	const void*fdt=context->fdt;
	acpi_dt_described_child child;
	uint64_t speed;
	if(claimed){
		int node=acpi_dt_next_owned(context,&mcu_gamepad_acpi,-1),uart=node<0?-1:acpi_dt_parent(fdt,node);
		if(uart<0)return;
		if(acpi_dt_get_integer(fdt,node,"max-speed",&speed)||!speed||speed>UINT32_MAX)speed=GAMEPAD_DEFAULT_SPEED;
		gamepad_publish(scope,context,uart,node,(uint32_t)speed);
		return;
	}
	if(!acpi_dt_described_serdev(fdt,GAMEPAD_COMPATIBLE,&child))return;
	int power=acpi_dt_described_reference(fdt,&child,"power-node");
	if(power<0){
		acpi_dt_warn("the described power node is not in the tree; %s not published",GAMEPAD_DEVICE);
		return;
	}
	uint32_t baud=0;
	if(acpi_dt_described_number(child.blob,child.node,"max-speed",&baud)==EINVAL){
		acpi_dt_warn("the description has a malformed max-speed; %s not published",GAMEPAD_DEVICE);
		return;
	}
	gamepad_publish(scope,context,child.parent,power,baud?:GAMEPAD_DEFAULT_SPEED);
}

const driver_acpi_ops mcu_gamepad_acpi={
	.dt_order=ACPI_DT_GAMEPAD,
	.dt_end=gamepad_end,
};

#ifdef ACPI_DT_HOST
static const of_match gamepad_matches[]={{.compatible=GAMEPAD_COMPATIBLE},{.compatible=NULL}};
ACPI_DRIVER_HOST(mcu_gamepad_acpi,gamepad_matches,false);
#endif
