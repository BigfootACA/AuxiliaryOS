/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* WCN Bluetooth on a GENI UART (BTH0). */

#include<kernel/soc/qcom/acpi.h>
#ifndef ACPI_DT_HOST
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#endif

#define BLUETOOTH_DEVICE_NAME "BTH0"
#define BLUETOOTH_HID "QCOMF18C"
#define BLUETOOTH_INIT_SPEED 115200
#define BLUETOOTH_FIFO_SIZE 0x20
#define BLUETOOTH_STA_PRESENT 0x0F
#define BLUETOOTH_MAX_DEPS 3
#define BLUETOOTH_FIRMWARE_DEP "\\_SB.SOCP"
#define BLUETOOTH_PMU_SUPPLY "vddaon-supply"
#define BLUETOOTH_ENABLE_GPIO "bt-enable-gpios"
#define BLUETOOTH_PMIC_GPIO "qcom,spmi-gpio"


/* The supply is a regulator of the WCN power sequencer: pmu/regulators/ldo. */
static int bluetooth_power_sequencer(const void*fdt,int node){
	const uint32_t*phandle=fdt_getprop(fdt,node,BLUETOOTH_PMU_SUPPLY,NULL);
	int regulator,regulators;
	if(!phandle)return -1;
	regulator=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(phandle[0]));
	if(regulator<0)return -1;
	regulators=acpi_dt_parent(fdt,regulator);
	if(regulators<0)return -1;
	return acpi_dt_parent(fdt,regulators);
}

/* Upstream gives the enable line to the WCN power sequencer; the vendor binding to the Bluetooth node as its reset. */
static const uint32_t*bluetooth_enable_cells(const void*fdt,int node){
	int pmu=bluetooth_power_sequencer(fdt,node);
	const uint32_t*cells=pmu>=0?acpi_dt_gpio_cells(fdt,pmu,BLUETOOTH_ENABLE_GPIO,NULL):NULL;
	return cells?cells:acpi_dt_gpio_cells(fdt,node,"qcom,bt-reset-gpio",NULL);
}

/* The port Bluetooth sits on: its parent upstream, the hsuart0 alias in a vendor tree. */
static const char*bluetooth_uart(acpi_dt_context*context,int node){
	const char*path=acpi_namespace_lookup(&context->namespace,acpi_dt_parent(context->fdt,node));
	int alias;
	if(path)return path;
	alias=acpi_dt_node_by_alias(context->fdt,"hsuart0");
	return alias>=0?acpi_namespace_lookup(&context->namespace,alias):NULL;
}

static bool bluetooth_add_enable(aml_bytes*resources,acpi_dt_context*context,const uint32_t*cells,const char**controller_path){
	const void*fdt=context->fdt;
	const uint32_t*sid;
	uint64_t base;
	uint32_t pin,flags;
	uint16_t line;
	int length,controller,pmic;
	if(!cells)return false;
	controller=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(cells[0]));
	if(controller<0)return false;
	pin=fdt32_to_cpu(cells[1]);
	flags=fdt32_to_cpu(cells[2]);
	if(acpi_dt_is_compatible(fdt,controller,BLUETOOTH_PMIC_GPIO)){
#if defined(ACPI_DT_HOST)||defined(CONFIG_SPMI_QCOM)
		pmic=acpi_dt_parent(fdt,controller);
		if(pmic<0)return false;
		sid=fdt_getprop(fdt,pmic,"reg",&length);
		if(!sid||length<(int)sizeof(uint32_t)||!pin)return false;
		if(acpi_dt_get_integer(fdt,controller,"reg",&base))return false;
		/* PMIC GPIO lines count from one. */
		if(spmi_pmic_interrupt_pin(fdt,fdt32_to_cpu(*sid),(uint32_t)(base>>8)+pin-1,0,&line))return false;
		*controller_path=DSDT_PMIC_GPIO_PATH;
#else
		/* Without the SPMI arbiter there is no PMIC GPIO namespace to name. */
		(void)pmic,(void)sid,(void)base,(void)length;
		return false;
#endif
	}else{
		if(pin>UINT16_MAX)return false;
		line=(uint16_t)pin;
		*controller_path=acpi_namespace_lookup(&context->namespace,controller);
		if(!*controller_path)return false;
	}
	aml_gen_rd_gpio_io(resources,line,(flags&1)!=0,*controller_path);
	acpi_dt_info(
		"enable line is %s pin %u (%s gpio %u)",
		*controller_path,(unsigned)line,fdt_get_name(fdt,controller,NULL),(unsigned)pin
	);
	return true;
}

static void bluetooth_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	aml_bytes device,resources;
	const char*dependencies[BLUETOOTH_MAX_DEPS];
	const char*uart_path,*gpio_path;
	const void*fdt=context->fdt;
	size_t count=0;
	if(index){
		acpi_dt_warn("%s is a second Bluetooth controller; not published",fdt_get_name(fdt,node,NULL));
		return;
	}
	uart_path=bluetooth_uart(context,node);
	if(!uart_path){
		acpi_dt_warn("the port under %s is not published; %s not published",fdt_get_name(fdt,node,NULL),BLUETOOTH_DEVICE_NAME);
		return;
	}
	aml_bytes_init(&resources);
	aml_gen_rd_uart(
		&resources,BLUETOOTH_INIT_SPEED,AML_RD_UART_FLOW_HARDWARE|AML_RD_UART_STOP_ONE|AML_RD_UART_DATA_EIGHT,
		AML_RD_UART_LINE_RTS|AML_RD_UART_LINE_CTS,BLUETOOTH_FIFO_SIZE,uart_path
	);
	dependencies[count++]=uart_path;
	dependencies[count++]=BLUETOOTH_FIRMWARE_DEP;
	if(bluetooth_add_enable(&resources,context,bluetooth_enable_cells(fdt,node),&gpio_path))dependencies[count++]=gpio_path;
	else acpi_dt_warn("%s has no usable enable line",fdt_get_name(fdt,node,NULL));
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(fdt,BLUETOOTH_HID).text);
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",BLUETOOTH_STA_PRESENT);
	dsdt_add_dependencies(&device,dependencies,count);
	aml_gen_current_resources(&device,&resources);
	dsdt_add_tree_path(&device,fdt,node);
	aml_gen_device(scope,BLUETOOTH_DEVICE_NAME,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,BLUETOOTH_DEVICE_NAME);
	acpi_dt_info("%s on %s (%s)",BLUETOOTH_DEVICE_NAME,uart_path,fdt_get_name(fdt,node,NULL));
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

const driver_acpi_ops qcom_bluetooth_acpi={
	.dt_order=ACPI_DT_BLUETOOTH,
	.dt_describe=bluetooth_add,
};

static of_match qcom_bluetooth_matches[]={
	{"qcom,wcn7850-bt",NULL},{"qcom,wcn7860-bt",NULL},
	{"qcom,peach-bt",NULL},
	/* The WCN7850 vendor binding names the Bluetooth half by its chip. */
	{"qcom,kiwi",NULL},{NULL,NULL},
};

ACPI_DRIVER_HOST(qcom_bluetooth_acpi,qcom_bluetooth_matches,true);
#ifndef ACPI_DT_HOST
static driver qcom_bluetooth_driver={
	.id="qcom-wcn-bluetooth",
	.name="Qualcomm WCN Bluetooth",
	.of=qcom_bluetooth_matches,
	.acpi=&qcom_bluetooth_acpi,
	.features={.describe_only=true},
};
REGISTER_DRIVER(qcom_bluetooth_driver);
#endif
