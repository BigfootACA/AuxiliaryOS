/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* SPMI arbiter (SPMI), its PMICs (PMIC, ABD, PMAP, PRTC), PMIC interrupts (PM01) and buttons (BTNS). */

#include<kernel/soc/qcom/acpi.h>
#include<stdio.h>
#ifndef ACPI_DT_HOST
#include<kernel/soc/qcom/spmi-pmic-arb.h>

static int spmi_arbiter(void*context,uint64_t core,uint32_t*version,uint32_t*features){
	(void)context;
	return qcom_spmi_pmic_arb_identity(core,version,features);
}

static void spmi_services_init(acpi_dt_services*services){
	services->spmi_arbiter=spmi_arbiter;
}
#endif

#define SPMI_DEVICE_NAME "SPMI"
#define SPMI_HID "QCOMF101"
#define SPMI_CID "PNP0CA2"

#define PMIC_DEVICE_NAME "PMIC"
#define PMIC_HID "QCOMF102"
#define PMIC_CID "PNP0CA3"

#define ABD_DEVICE_NAME "ABD"
#define ABD_HID "QCOMF106"
#define ABD_DEPENDENCY "\\_SB.PEP0"
#define ABD_REGION_NAME "ROP1"
#define ABD_REGION_SPACE 0x09
#define ABD_REGION_LENGTH 0x100

#define PMAP_DEVICE_NAME "PMAP"
#define PMAP_HID "QCOMF107"
#define PMAP_ABD_PORT 2

#define PMAP_REGISTER_FIELD "REGF"
#define PMAP_REGISTER_BYTES 16
#define PMAP_REGISTER_BUFFER_SIZE 18
#define PMAP_REGISTER_BUFFER "RBUF"
#define PMAP_REGISTER_SID "RSID"
#define PMAP_REGISTER_ADDRESS "RADR"
#define PMAP_REGISTER_DATA "RDAT"
#define PMAP_REGISTER_STATUS "RSTS"

static const char*const pmap_dependencies[]={"\\_SB.PMIC","\\_SB.ABD","\\_SB.SCM0"};

#define PRTC_DEVICE_NAME "PRTC"
#define PRTC_HID "ACPI000E"
#define PRTC_DEPENDENCY "\\_SB.PMAP"
#define PRTC_CAPABILITIES 0x04
#define PRTC_REGION "\\_SB.ABD.ROP1"
#define PRTC_CONTROLLER "\\_SB.ABD"
#define PRTC_FIELD_NAME "FLD0"
#define PRTC_TRANSFER_BYTES 24
#define PRTC_BUFFER_NAME "BUFF"
#define PRTC_GET_BUFFER_SIZE 26
#define PRTC_SET_BUFFER_SIZE 50
#define PRTC_STATUS_NAME "STAT"
#define PRTC_TIME_NAME "TME1"
#define PRTC_TIMER_NAME "ACT1"
#define PRTC_WAKE_NAME "ACW1"
#define PRTC_TIME_BIT 16
#define PRTC_TIME_BITS 128
#define PRTC_TIMER_BIT 144
#define PRTC_WAKE_BIT 176
#define PRTC_WORD_BITS 32

static const char*const rtc_compatibles[]={"qcom,pmk8350-rtc","qcom,pm8941-rtc"};


#define SPMI_HW_VERSION_MAJOR_SHIFT 28
#define SPMI_HW_VERSION_MAJOR_MASK 0xF

#define SPMI_V5_PERIPHERALS_MASK 0x3FF
#define SPMI_V5_PVC_PORTS_SHIFT 16
#define SPMI_V5_PVC_PORTS_MASK 0x3F
#define SPMI_V5_PIC_ACC_SHIFT 22
#define SPMI_V5_PIC_ACC_MASK 0x3FF

#define SPMI_V7_PERIPHERALS_MASK 0x7FF
#define SPMI_V7_PVC_PORTS_SHIFT 16
#define SPMI_V7_PVC_PORTS_MASK 0x1F
#define SPMI_V7_PIC_ACC_SHIFT 21
#define SPMI_V7_PIC_ACC_MASK 0x7FF

#define SPMI_MAX_WINDOWS 8

#define SPMI_CONF_SIZE 26

#define SPMI_CONF_APP_OWNER 0
#define SPMI_CONF_POLLING_MODE 1
#define SPMI_CONF_RESERVED_CHAN_EN 2
#define SPMI_CONF_RESERVED_CHAN 3
#define SPMI_CONF_DYNAMIC_CHAN_EN 5
#define SPMI_CONF_NUM_CHANNELS 6
#define SPMI_CONF_PORT_PRIORITIES 8
#define SPMI_CONF_PVC_PORTS 9
#define SPMI_CONF_PVC_PORT_PPIDS 10
#define SPMI_CONF_MASTERS 11
#define SPMI_CONF_MAPPING_ENTRIES 12
#define SPMI_CONF_PIC_ACC_STATUS 14
#define SPMI_CONF_PROG_RAM_REGS 15
#define SPMI_CONF_NUM_DEVICES 17
#define SPMI_CONF_BASE_ADDRESS 18
#define SPMI_CONF_BASE_SIZE 22

#define SPMI_DEFAULT_POLLING_MODE 1
#define SPMI_DEFAULT_NUM_DEVICES 1

#define PMIC_SLOT_COUNT 10
#define PMIC_SLOT_ABSENT 16

#define SPMI_ARBITER_COMPATIBLE "qcom,spmi-pmic-arb"

#define PM01_DEVICE_NAME "PM01"
#define PM01_HID "QCOMF112"
#define PM01_IRQ_METHOD "PMIQ"
#define PM01_IRQ_NAME "periph_irq"
#define PM01_GPIO_COMPATIBLE "qcom,spmi-gpio"
#define PM01_DSM_UUID "4f248f40-d5e2-499f-834c-27758ea1cd3f"
#define PM01_PINS_PER_PERIPH 8
#define PM01_MAX_PERIPHS 128
#define PM01_NOT_IO 0xFF
#define PM01_IRQ_CELLS 4
#define PM01_EDGE_BOTH 3
#define PM01_FIELDS 6

#define BTNS_DEVICE_NAME "BTNS"
#define BTNS_HID "ACPI0011"
#define BTNS_COMPATIBLE "-pwrkey"
#define BTNS_DSD_UUID "fa6bd625-9ce8-470d-a2c7-b3ca36c4282e"
#define BTNS_KEY_POWER 116
#define BTNS_USAGE_PAGE_DESKTOP 0x01
#define BTNS_USAGE_DEVICE_CONTROL 0x0D
#define BTNS_USAGE_POWER_DOWN 0x81
#define BTNS_USAGE_PAGE_CONSUMER 0x0C
#define BTNS_USAGE_VOLUME_UP 0xE9
#define BTNS_USAGE_VOLUME_DOWN 0xEA
#define BTNS_KEY_VOLUME_DOWN 114
#define BTNS_KEY_VOLUME_UP 115
#define BTNS_RESIN_COMPATIBLE "-resin"
#define BTNS_GPIO_KEYS_COMPATIBLE "gpio-keys"
#define BTNS_IRQ_CELLS 4

typedef struct pm01_periph{
	uint32_t sid;
	uint32_t pmic;
	uint32_t periph;
	uint32_t irq_count;
	uint32_t gpio;
	uint8_t both_mask;
}pm01_periph;

static int spmi_register_span(const void*fdt,int node,uint64_t*base,uint64_t*size){
	uint64_t start,length,first=UINT64_MAX,last=0;
	size_t index;
	for(index=0;index<SPMI_MAX_WINDOWS;index++){
		if(acpi_dt_get_reg(fdt,node,index,&start,&length))break;
		if(!length)continue;
		if(start<first)first=start;
		if(start+length>last)last=start+length;
	}
	if(!index||last<=first||last>UINT32_MAX)return ENOENT;
	*base=first;
	*size=last-first;
	return 0;
}

static void spmi_put_big_endian(uint8_t*bytes,uint32_t value,size_t width){
	for(size_t i=0;i<width;i++)bytes[i]=(uint8_t)(value>>((width-1-i)*8));
}

static int spmi_read_generics(acpi_dt_context*context,uint64_t core,uint32_t*channels,uint32_t*pvc_ports,uint32_t*pic_acc_status){
	/* Without the probed arbiter's values it reads as unmapped, all ones. */
	uint32_t version=UINT32_MAX,features=UINT32_MAX;
	if(!context->services.spmi_arbiter||context->services.spmi_arbiter(context->services.context,core,&version,&features))
		version=features=UINT32_MAX;
	uint32_t major=(version>>SPMI_HW_VERSION_MAJOR_SHIFT)&SPMI_HW_VERSION_MAJOR_MASK;
	if(!version||version==UINT32_MAX){
		acpi_dt_error(
			"the arbiter at 0x%llx reads back 0x%x; its generics cannot be asked for",
			(unsigned long long)core,(unsigned)version
		);
		return EIO;
	}
	if(major>=7){
		*channels=features&SPMI_V7_PERIPHERALS_MASK;
		*pvc_ports=(features>>SPMI_V7_PVC_PORTS_SHIFT)&SPMI_V7_PVC_PORTS_MASK;
		*pic_acc_status=(features>>SPMI_V7_PIC_ACC_SHIFT)&SPMI_V7_PIC_ACC_MASK;
	}else{
		*channels=features&SPMI_V5_PERIPHERALS_MASK;
		*pvc_ports=(features>>SPMI_V5_PVC_PORTS_SHIFT)&SPMI_V5_PVC_PORTS_MASK;
		*pic_acc_status=(features>>SPMI_V5_PIC_ACC_SHIFT)&SPMI_V5_PIC_ACC_MASK;
	}
	acpi_dt_info(
		"arbiter v%u at 0x%llx: %u channels, %u PVC ports, %u PIC status registers",
		(unsigned)major,(unsigned long long)core,(unsigned)*channels,(unsigned)*pvc_ports,(unsigned)*pic_acc_status
	);
	return *channels?0:EIO;
}

static int spmi_add_conf(aml_bytes*device,acpi_dt_context*context,int node,uint64_t base,uint64_t size){
	aml_bytes value,body;
	uint8_t conf[SPMI_CONF_SIZE];
	uint32_t channels,pvc_ports,pic_acc_status,owner=0;
	const uint32_t*cell;
	int length;
	if(spmi_read_generics(context,base,&channels,&pvc_ports,&pic_acc_status))return EIO;
	cell=fdt_getprop(context->fdt,node,"qcom,ee",&length);
	if(cell&&length>=(int)sizeof(uint32_t))owner=fdt32_to_cpu(*cell);
	memset(conf,0,sizeof(conf));
	conf[SPMI_CONF_APP_OWNER]=(uint8_t)owner;
	conf[SPMI_CONF_POLLING_MODE]=SPMI_DEFAULT_POLLING_MODE;
	conf[SPMI_CONF_NUM_DEVICES]=SPMI_DEFAULT_NUM_DEVICES;
	spmi_put_big_endian(&conf[SPMI_CONF_NUM_CHANNELS],channels,2);
	conf[SPMI_CONF_PVC_PORTS]=(uint8_t)pvc_ports;
	conf[SPMI_CONF_PIC_ACC_STATUS]=(uint8_t)pic_acc_status;
	if(channels>0){
		conf[SPMI_CONF_RESERVED_CHAN_EN]=1;
		spmi_put_big_endian(&conf[SPMI_CONF_RESERVED_CHAN],channels-1,2);
	}
	spmi_put_big_endian(&conf[SPMI_CONF_BASE_ADDRESS],(uint32_t)base,4);
	spmi_put_big_endian(&conf[SPMI_CONF_BASE_SIZE],(uint32_t)size,4);
	aml_bytes_init(&value);
	aml_gen_buffer(&value,conf,sizeof(conf));
	aml_bytes_init(&body);
	aml_gen_return(&body,&value);
	aml_gen_method(device,"CONF",0,false,&body);
	aml_bytes_free(&body);
	aml_bytes_free(&value);
	return 0;
}

static acpi_dt_services spmi_services;

/* A vendor tree shared across boards lists PMICs this one does not fit. */
static bool spmi_pmic_fitted(const void*fdt,int pmic){
	if(!acpi_dt_is_enabled(fdt,pmic))return false;
	return !spmi_services.absent||!spmi_services.absent(spmi_services.context,pmic);
}

/* Each slave id once: a vendor tree may list several PMIC variants at one. */
static size_t spmi_collect_slave_ids(const void*fdt,int node,uint32_t*slave_ids,size_t capacity){
	size_t count=0,i;
	int child;
	fdt_for_each_subnode(child,fdt,node){
		const uint32_t*cell;
		int length;
		if(count>=capacity)break;
		if(!spmi_pmic_fitted(fdt,child))continue;
		cell=fdt_getprop(fdt,child,"reg",&length);
		if(!cell||length<(int)sizeof(uint32_t))continue;
		for(i=0;i<count&&slave_ids[i]!=fdt32_to_cpu(*cell);i++);
		if(i==count)slave_ids[count++]=fdt32_to_cpu(*cell);
	}
	return count;
}

static void spmi_add_abd(aml_bytes*scope,const void*fdt){
	aml_bytes device;
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(fdt,ABD_HID).text);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	dsdt_add_dependency(&device,ABD_DEPENDENCY);
	aml_gen_operation_region(&device,ABD_REGION_NAME,ABD_REGION_SPACE,0,ABD_REGION_LENGTH);
	aml_gen_device(scope,ABD_DEVICE_NAME,&device);
	acpi_dt_info("%s is %s",ABD_DEVICE_NAME,dsdt_soc_hid(fdt,ABD_HID).text);
	aml_bytes_free(&device);
}

static void spmi_register_store(aml_bytes*body,const char*source,const char*target){
	aml_bytes from,to;
	aml_bytes_init(&from);
	aml_gen_name_ref(&from,source);
	aml_bytes_init(&to);
	aml_gen_name_ref(&to,target);
	aml_gen_store(body,&from,&to);
	aml_bytes_free(&from);
	aml_bytes_free(&to);
}

static void spmi_add_register_read(aml_bytes*device){
	aml_bytes body,value,source,connection,predicate,left,right,statement;
	static const char*const targets[]={PMAP_REGISTER_SID,PMAP_REGISTER_ADDRESS};
	aml_bytes_init(&connection);
	aml_gen_rd_i2c(&connection,PMAP_ABD_PORT,0,PRTC_CONTROLLER);
	aml_gen_connection_field(
		device,PRTC_REGION,AML_FIELD_ACCESS_BUFFER,&connection,
		AML_FIELD_ACCESS_BUFFER,AML_FIELD_ATTRIB_RAW_BYTES,PMAP_REGISTER_BYTES,
		PMAP_REGISTER_FIELD,PMAP_REGISTER_BYTES*8
	);
	aml_bytes_free(&connection);
	aml_bytes_init(&body);
	aml_bytes_init(&value);
	aml_gen_sized_buffer(&value,PMAP_REGISTER_BUFFER_SIZE);
	aml_gen_name_bytes(&body,PMAP_REGISTER_BUFFER,&value);
	aml_bytes_free(&value);
	aml_bytes_init(&source);
	aml_gen_name_ref(&source,PMAP_REGISTER_BUFFER);
	aml_gen_create_dword_field(&body,&source,2,PMAP_REGISTER_SID);
	aml_gen_create_dword_field(&body,&source,6,PMAP_REGISTER_ADDRESS);
	aml_gen_create_dword_field(&body,&source,10,PMAP_REGISTER_DATA);
	aml_gen_create_dword_field(&body,&source,14,PMAP_REGISTER_STATUS);
	aml_bytes_free(&source);
	for(uint8_t arg=0;arg<ARRAY_SIZE(targets);arg++){
		aml_bytes_init(&value);
		aml_gen_arg(&value,arg);
		aml_bytes_init(&source);
		aml_gen_name_ref(&source,targets[arg]);
		aml_gen_store(&body,&value,&source);
		aml_bytes_free(&source);
		aml_bytes_free(&value);
	}
	spmi_register_store(&body,PMAP_REGISTER_BUFFER,PMAP_REGISTER_FIELD);
	spmi_register_store(&body,PMAP_REGISTER_FIELD,PMAP_REGISTER_BUFFER);
	aml_bytes_init(&left);
	aml_gen_name_ref(&left,PMAP_REGISTER_STATUS);
	aml_bytes_init(&right);
	aml_gen_integer(&right,0);
	aml_bytes_init(&predicate);
	aml_gen_not_equal(&predicate,&left,&right);
	aml_bytes_free(&left);
	aml_bytes_free(&right);
	aml_bytes_init(&value);
	aml_gen_integer(&value,0);
	aml_bytes_init(&statement);
	aml_gen_return(&statement,&value);
	aml_bytes_free(&value);
	aml_gen_if_else(&body,&predicate,&statement,NULL);
	aml_bytes_free(&predicate);
	aml_bytes_free(&statement);
	aml_bytes_init(&value);
	aml_gen_name_ref(&value,PMAP_REGISTER_DATA);
	aml_gen_return(&body,&value);
	aml_bytes_free(&value);
	aml_gen_method(device,SPMI_REGISTER_READ_METHOD,2,true,&body);
	aml_bytes_free(&body);
}

static void spmi_add_pmic_apps(aml_bytes*scope,const void*fdt){
	aml_bytes device,body,value,resources;
	aml_bytes_init(&value);
	aml_gen_integer(&value,PMAP_ABD_PORT);
	aml_bytes_init(&body);
	aml_gen_return(&body,&value);
	aml_bytes_init(&resources);
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(fdt,PMAP_HID).text);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	dsdt_add_dependencies(&device,pmap_dependencies,ARRAY_SIZE(pmap_dependencies));
	aml_gen_method(&device,"GEPT",0,false,&body);
	spmi_add_register_read(&device);
	aml_gen_current_resources(&device,&resources);
	aml_gen_device(scope,PMAP_DEVICE_NAME,&device);
	acpi_dt_info("%s is %s",PMAP_DEVICE_NAME,dsdt_soc_hid(fdt,PMAP_HID).text);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
	aml_bytes_free(&body);
	aml_bytes_free(&value);
}

static void spmi_rtc_buffer_fields(aml_bytes*body,size_t size,bool with_status){
	aml_bytes value,source;
	aml_bytes_init(&value);
	aml_gen_sized_buffer(&value,size);
	aml_gen_name_bytes(body,PRTC_BUFFER_NAME,&value);
	aml_bytes_free(&value);
	aml_bytes_init(&source);
	aml_gen_name_ref(&source,PRTC_BUFFER_NAME);
	if(with_status)aml_gen_create_byte_field(body,&source,0,PRTC_STATUS_NAME);
	aml_gen_create_field(body,&source,PRTC_TIME_BIT,PRTC_TIME_BITS,PRTC_TIME_NAME);
	aml_gen_create_field(body,&source,PRTC_TIMER_BIT,PRTC_WORD_BITS,PRTC_TIMER_NAME);
	aml_gen_create_field(body,&source,PRTC_WAKE_BIT,PRTC_WORD_BITS,PRTC_WAKE_NAME);
	aml_bytes_free(&source);
}

static void spmi_rtc_store(aml_bytes*body,const aml_bytes*source,const char*target){
	aml_bytes name;
	aml_bytes_init(&name);
	aml_gen_name_ref(&name,target);
	aml_gen_store(body,source,&name);
	aml_bytes_free(&name);
}

static void spmi_rtc_get_time(aml_bytes*device){
	aml_bytes body,value;
	aml_bytes_init(&body);
	spmi_rtc_buffer_fields(&body,PRTC_GET_BUFFER_SIZE,false);
	aml_bytes_init(&value);
	aml_gen_name_ref(&value,PRTC_FIELD_NAME);
	spmi_rtc_store(&body,&value,PRTC_BUFFER_NAME);
	aml_bytes_free(&value);
	aml_bytes_init(&value);
	aml_gen_name_ref(&value,PRTC_TIME_NAME);
	aml_gen_return(&body,&value);
	aml_bytes_free(&value);
	aml_gen_method(device,"_GRT",0,false,&body);
	aml_bytes_free(&body);
}

static void spmi_rtc_set_time(aml_bytes*device){
	aml_bytes body,value,inner,predicate,left,right,statement;
	aml_bytes_init(&body);
	spmi_rtc_buffer_fields(&body,PRTC_SET_BUFFER_SIZE,true);
	aml_bytes_init(&value);
	aml_gen_integer(&value,0);
	spmi_rtc_store(&body,&value,PRTC_TIMER_NAME);
	aml_bytes_free(&value);
	aml_bytes_init(&value);
	aml_gen_arg(&value,0);
	spmi_rtc_store(&body,&value,PRTC_TIME_NAME);
	aml_bytes_free(&value);
	aml_bytes_init(&value);
	aml_gen_integer(&value,0);
	spmi_rtc_store(&body,&value,PRTC_WAKE_NAME);
	aml_bytes_free(&value);
	/* Store(Store(BUFF,FLD0),BUFF): the write returns the status buffer. */
	aml_bytes_init(&value);
	aml_gen_name_ref(&value,PRTC_BUFFER_NAME);
	aml_bytes_init(&inner);
	spmi_rtc_store(&inner,&value,PRTC_FIELD_NAME);
	aml_bytes_free(&value);
	spmi_rtc_store(&body,&inner,PRTC_BUFFER_NAME);
	aml_bytes_free(&inner);
	aml_bytes_init(&left);
	aml_gen_name_ref(&left,PRTC_STATUS_NAME);
	aml_bytes_init(&right);
	aml_gen_integer(&right,0);
	aml_bytes_init(&predicate);
	aml_gen_not_equal(&predicate,&left,&right);
	aml_bytes_free(&left);
	aml_bytes_free(&right);
	aml_bytes_init(&value);
	aml_gen_integer(&value,1);
	aml_bytes_init(&statement);
	aml_gen_return(&statement,&value);
	aml_bytes_free(&value);
	aml_gen_if_else(&body,&predicate,&statement,NULL);
	aml_bytes_free(&predicate);
	aml_bytes_free(&statement);
	aml_bytes_init(&value);
	aml_gen_integer(&value,0);
	aml_gen_return(&body,&value);
	aml_bytes_free(&value);
	aml_gen_method(device,"_SRT",1,false,&body);
	aml_bytes_free(&body);
}

static void spmi_add_rtc(aml_bytes*scope,const void*fdt){
	aml_bytes device,body,value,connection;
	int node=-FDT_ERR_NOTFOUND;
	for(size_t i=0;i<ARRAY_SIZE(rtc_compatibles);i++){
		node=acpi_dt_find_compatible(fdt,rtc_compatibles[i]);
		if(node>=0)break;
	}
	if(node<0||!acpi_dt_is_enabled(fdt,node)){
		acpi_dt_info("no enabled PMIC RTC; %s not published",PRTC_DEVICE_NAME);
		return;
	}
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",PRTC_HID);
	dsdt_add_dependency(&device,PRTC_DEPENDENCY);
	aml_bytes_init(&value);
	aml_gen_integer(&value,PRTC_CAPABILITIES);
	aml_bytes_init(&body);
	aml_gen_return(&body,&value);
	aml_bytes_free(&value);
	aml_gen_method(&device,"_GCP",0,false,&body);
	aml_bytes_free(&body);
	aml_bytes_init(&connection);
	aml_gen_rd_i2c(&connection,PMAP_ABD_PORT,0,PRTC_CONTROLLER);
	aml_gen_connection_field(
		&device,PRTC_REGION,AML_FIELD_ACCESS_BUFFER,&connection,
		AML_FIELD_ACCESS_BUFFER,AML_FIELD_ATTRIB_RAW_BYTES,PRTC_TRANSFER_BYTES,
		PRTC_FIELD_NAME,PRTC_TRANSFER_BYTES*8
	);
	aml_bytes_free(&connection);
	spmi_rtc_get_time(&device);
	spmi_rtc_set_time(&device);
	aml_gen_device(scope,PRTC_DEVICE_NAME,&device);
	acpi_dt_info("%s is %s (%s)",PRTC_DEVICE_NAME,PRTC_HID,fdt_get_name(fdt,node,NULL));
	aml_bytes_free(&device);
}

static pm01_periph*pm01_periph_for(
	pm01_periph*periphs,size_t*count,const uint32_t*slave_ids,size_t slave_count,uint32_t sid,uint32_t periph
){
	size_t i;
	for(i=0;i<*count;i++)if(periphs[i].sid==sid&&periphs[i].periph==periph)return &periphs[i];
	if(*count>=PM01_MAX_PERIPHS)return NULL;
	for(i=0;i<slave_count;i++)if(slave_ids[i]==sid)break;
	if(i==slave_count)return NULL;
	periphs[*count].sid=sid;
	periphs[*count].pmic=(uint32_t)i;
	periphs[*count].periph=periph;
	periphs[*count].irq_count=0;
	periphs[*count].gpio=PM01_NOT_IO;
	periphs[*count].both_mask=0;
	return &periphs[(*count)++];
}

/* Pins of the PMIC GPIO blocks a vendor tree lists without gpio-ranges. */
static const struct{
	const char*compatible;
	uint32_t pins;
}pm01_gpio_pins[]={
	{"qcom,pm8550-gpio",12},
	{"qcom,pm8550ve-gpio",8},
	{"qcom,pm8550vs-gpio",6},
	{"qcom,pmd802x-gpio",4},
	{"qcom,pmih010x-gpio",18},
	{"qcom,pmk8550-gpio",6},
	{"qcom,pmr735d-gpio",2},
};

static uint32_t pm01_gpio_count(const void*fdt,int node){
	int length;
	const uint32_t*cells=fdt_getprop(fdt,node,"gpio-ranges",&length);
	if(cells&&length>=(int)(4*sizeof(uint32_t)))return fdt32_to_cpu(cells[3]);
	for(size_t i=0;i<ARRAY_SIZE(pm01_gpio_pins);i++)
		if(acpi_dt_is_compatible(fdt,node,pm01_gpio_pins[i].compatible))return pm01_gpio_pins[i].pins;
	return 0;
}

static void pm01_collect_node(
	const void*fdt,int node,uint32_t sid,pm01_periph*periphs,size_t*count,const uint32_t*slave_ids,size_t slave_count
){
	const uint32_t*cells;
	pm01_periph*entry;
	uint64_t base;
	int length;
	if(acpi_dt_is_compatible(fdt,node,PM01_GPIO_COMPATIBLE)&&!acpi_dt_get_integer(fdt,node,"reg",&base)){
		uint32_t pins=pm01_gpio_count(fdt,node);
		if(pins){
			for(uint32_t i=0;i<pins;i++){
				entry=pm01_periph_for(periphs,count,slave_ids,slave_count,sid,(uint32_t)(base>>8)+i);
				if(!entry)break;
				entry->gpio=i;
				if(!entry->irq_count)entry->irq_count=1;
			}
		}
	}
	/* Interrupts with their own parent are not PMIC peripheral interrupts. */
	if(fdt_getprop(fdt,node,"interrupt-parent",NULL))return;
	cells=fdt_getprop(fdt,node,"interrupts",&length);
	if(!cells||length%(PM01_IRQ_CELLS*sizeof(uint32_t)))return;
	for(uint32_t i=0;i<length/(PM01_IRQ_CELLS*sizeof(uint32_t));i++){
		uint32_t irq=fdt32_to_cpu(cells[i*PM01_IRQ_CELLS+2]);
		uint32_t type=fdt32_to_cpu(cells[i*PM01_IRQ_CELLS+3]);
		if(irq>=PM01_PINS_PER_PERIPH)continue;
		entry=pm01_periph_for(
			periphs,count,slave_ids,slave_count,
			fdt32_to_cpu(cells[i*PM01_IRQ_CELLS]),fdt32_to_cpu(cells[i*PM01_IRQ_CELLS+1])
		);
		if(!entry)continue;
		if(entry->irq_count<irq+1)entry->irq_count=irq+1;
		if(type==PM01_EDGE_BOTH)entry->both_mask|=(uint8_t)(1U<<irq);
	}
}

static size_t pm01_collect(const void*fdt,int node,const uint32_t*slave_ids,size_t slave_count,pm01_periph*periphs){
	size_t count=0;
	int pmic,child,depth,length;
	const uint32_t*reg;
	fdt_for_each_subnode(pmic,fdt,node){
		if(!spmi_pmic_fitted(fdt,pmic))continue;
		reg=fdt_getprop(fdt,pmic,"reg",&length);
		if(!reg||length<(int)sizeof(uint32_t))continue;
		depth=0;
		for(child=fdt_next_node(fdt,pmic,&depth);child>=0&&depth>0;child=fdt_next_node(fdt,child,&depth)){
			if(!acpi_dt_is_enabled(fdt,child))continue;
			pm01_collect_node(fdt,child,fdt32_to_cpu(*reg),periphs,&count,slave_ids,slave_count);
		}
	}
	return count;
}

/* PM01 numbers eight pins per collected peripheral, in tree order. */
int spmi_pmic_interrupt_pin(const void*fdt,uint32_t sid,uint32_t periph,uint32_t irq,uint16_t*pin){
	static pm01_periph periphs[PM01_MAX_PERIPHS];
	uint32_t slave_ids[PMIC_SLOT_COUNT];
	size_t slave_count,count;
	int node=acpi_dt_next_compatible(fdt,-1,SPMI_ARBITER_COMPATIBLE);
	if(node<0||irq>=PM01_PINS_PER_PERIPH)return ENOENT;
	slave_count=spmi_collect_slave_ids(fdt,node,slave_ids,ARRAY_SIZE(slave_ids));
	count=pm01_collect(fdt,node,slave_ids,slave_count,periphs);
	for(size_t i=0;i<count;i++)if(periphs[i].sid==sid&&periphs[i].periph==periph&&irq<periphs[i].irq_count){
		*pin=(uint16_t)(i*PM01_PINS_PER_PERIPH+irq);
		return 0;
	}
	return ENOENT;
}

static bool spmi_add_pmic_gpio(aml_bytes*scope,const void*fdt,int node,const uint32_t*slave_ids,size_t slave_count){
	static pm01_periph periphs[PM01_MAX_PERIPHS];
	static uint32_t both_pins[PM01_MAX_PERIPHS*PM01_PINS_PER_PERIPH];
	static const uint8_t functions01[]={0x03};
	static const uint8_t functions0[]={0x01};
	aml_dsm_function dsm[2];
	aml_bytes device,resources,elements,entry,package,body;
	char path[DSDT_MAX_TREE_PATH];
	size_t count,both_count=0;
	uint32_t gsiv;
	int irq_index=fdt_stringlist_search(fdt,node,"interrupt-names",PM01_IRQ_NAME);
	if(irq_index<0||acpi_dt_get_interrupt(fdt,node,(size_t)irq_index,&gsiv,NULL)){
		acpi_dt_warn("%s has no %s; %s not published",fdt_get_name(fdt,node,NULL),PM01_IRQ_NAME,PM01_DEVICE_NAME);
		return false;
	}
	count=pm01_collect(fdt,node,slave_ids,slave_count,periphs);
	if(!count){
		acpi_dt_warn("no PMIC GPIO or interrupt; %s not published",PM01_DEVICE_NAME);
		return false;
	}
	aml_bytes_init(&elements);
	for(size_t i=0;i<count;i++){
		aml_bytes_init(&entry);
		aml_gen_integer(&entry,i*PM01_PINS_PER_PERIPH);
		aml_gen_integer(&entry,periphs[i].sid);
		aml_gen_integer(&entry,periphs[i].pmic);
		aml_gen_integer(&entry,periphs[i].periph);
		aml_gen_integer(&entry,periphs[i].irq_count);
		aml_gen_integer(&entry,periphs[i].gpio);
		aml_gen_package(&elements,PM01_FIELDS,&entry);
		aml_bytes_free(&entry);
		for(uint32_t irq=0;irq<PM01_PINS_PER_PERIPH;irq++)
			if(periphs[i].both_mask&(1U<<irq))both_pins[both_count++]=(uint32_t)(i*PM01_PINS_PER_PERIPH)+irq;
	}
	aml_bytes_init(&package);
	aml_gen_package(&package,count,&elements);
	aml_bytes_free(&elements);
	aml_bytes_init(&body);
	aml_gen_return(&body,&package);
	aml_bytes_free(&package);
	aml_bytes_init(&resources);
	aml_gen_rd_interrupt(&resources,AML_RD_INT_CONSUMER|AML_RD_INT_SHARED,&gsiv,1);
	memset(dsm,0,sizeof(dsm));
	dsm[0].function=0;
	dsm[0].kind=AML_DSM_RETURN_BUFFER;
	dsm[0].bytes=both_count?functions01:functions0;
	dsm[0].size=1;
	dsm[1].function=1;
	dsm[1].kind=AML_DSM_RETURN_PACKAGE;
	dsm[1].integers=both_pins;
	dsm[1].integer_count=both_count;
	snprintf(path,sizeof(path),"%s.%s",DSDT_SYSTEM_BUS,PMIC_DEVICE_NAME);
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(fdt,PM01_HID).text);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",1);
	dsdt_add_dependency(&device,path);
	aml_gen_current_resources(&device,&resources);
	aml_gen_method(&device,PM01_IRQ_METHOD,0,false,&body);
	aml_gen_dsm(&device,PM01_DSM_UUID,dsm,both_count?2:1);
	aml_gen_device(scope,PM01_DEVICE_NAME,&device);
	acpi_dt_info(
		"%s is %s, GSIV %u, %u peripherals, %u ActiveBoth pins",
		PM01_DEVICE_NAME,dsdt_soc_hid(fdt,PM01_HID).text,(unsigned)gsiv,(unsigned)count,(unsigned)both_count
	);
	for(size_t i=0;i<count;i++)acpi_dt_info(
		"pin %u sid %u pmic %u periph 0x%x irqs %u gpio %u",
		(unsigned)(i*PM01_PINS_PER_PERIPH),(unsigned)periphs[i].sid,(unsigned)periphs[i].pmic,
		(unsigned)periphs[i].periph,(unsigned)periphs[i].irq_count,(unsigned)periphs[i].gpio
	);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
	aml_bytes_free(&body);
	return true;
}

static void spmi_add_button_usage(aml_bytes*elements,uint32_t index,uint32_t parent,uint32_t pin,uint32_t page,uint32_t usage){
	aml_bytes values;
	aml_bytes_init(&values);
	aml_gen_integer(&values,index);
	aml_gen_integer(&values,parent);
	aml_gen_integer(&values,pin);
	aml_gen_integer(&values,page);
	aml_gen_integer(&values,usage);
	aml_gen_package(elements,5,&values);
	aml_bytes_free(&values);
}

static bool spmi_button_line(const acpi_dt_context*context,int node,uint16_t*pin,const char**controller){
	const void*fdt=context->fdt;
	const uint32_t*cells,*sid;
	uint64_t base;
	uint32_t line;
	int length,gpio,pmic;
	cells=fdt_getprop(fdt,node,"interrupts",&length);
	if(cells&&length>=(int)(BTNS_IRQ_CELLS*sizeof(uint32_t))&&!fdt_getprop(fdt,node,"interrupt-parent",NULL)){
		if(spmi_pmic_interrupt_pin(fdt,fdt32_to_cpu(cells[0]),fdt32_to_cpu(cells[1]),fdt32_to_cpu(cells[2]),pin))return false;
		*controller=DSDT_PMIC_GPIO_PATH;
		return true;
	}
	cells=fdt_getprop(fdt,node,"gpios",&length);
	if(!cells||length<(int)(2*sizeof(uint32_t)))return false;
	gpio=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(cells[0]));
	if(gpio<0)return false;
	line=fdt32_to_cpu(cells[1]);
	if(acpi_dt_is_compatible(fdt,gpio,PM01_GPIO_COMPATIBLE)){
		pmic=acpi_dt_parent(fdt,gpio);
		if(pmic<0)return false;
		sid=fdt_getprop(fdt,pmic,"reg",&length);
		/* PMIC GPIO lines count from one. */
		if(
			!sid||length<(int)sizeof(uint32_t)||!line||acpi_dt_get_integer(fdt,gpio,"reg",&base)||
			spmi_pmic_interrupt_pin(fdt,fdt32_to_cpu(*sid),(uint32_t)(base>>8)+line-1,0,pin)
		)return false;
		*controller=DSDT_PMIC_GPIO_PATH;
		return true;
	}
	if(line>UINT16_MAX)return false;
	*controller=acpi_namespace_lookup(&context->namespace,gpio);
	if(!*controller)return false;
	*pin=(uint16_t)line;
	return true;
}

static uint32_t spmi_add_volume_buttons(aml_bytes*resources,aml_bytes*usages,const acpi_dt_context*context,uint32_t index){
	static const struct{
		uint64_t code;
		uint32_t usage;
	}keys[]={
		{BTNS_KEY_VOLUME_UP,BTNS_USAGE_VOLUME_UP},
		{BTNS_KEY_VOLUME_DOWN,BTNS_USAGE_VOLUME_DOWN},
	};
	const void*fdt=context->fdt;
	const char*controller;
	uint64_t code;
	uint16_t pin;
	uint32_t added=0;
	for(size_t key=0;key<ARRAY_SIZE(keys);key++){
		for(int node=fdt_next_node(fdt,-1,NULL);node>=0;node=fdt_next_node(fdt,node,NULL)){
			if(
				!acpi_dt_is_enabled(fdt,node)||
				acpi_dt_get_integer(fdt,node,"linux,code",&code)||code!=keys[key].code
			)continue;
			if(
				!acpi_dt_compatible_contains(fdt,node,BTNS_RESIN_COMPATIBLE)&&
				!acpi_dt_is_compatible(fdt,acpi_dt_parent(fdt,node),BTNS_GPIO_KEYS_COMPATIBLE)
			)continue;
			if(!spmi_button_line(context,node,&pin,&controller)){
				acpi_dt_warn("%s has no usable line",fdt_get_name(fdt,node,NULL));
				continue;
			}
			aml_gen_rd_gpio_int(
				resources,pin,AML_RD_GPIO_INT_EDGE|AML_RD_GPIO_INT_ACTIVE_BOTH|AML_RD_GPIO_INT_WAKE,
				AML_RD_GPIO_PULL_UP,controller,NULL,0
			);
			spmi_add_button_usage(usages,1,index+added,1,BTNS_USAGE_PAGE_CONSUMER,keys[key].usage);
			acpi_dt_info("%s is %s pin %u",fdt_get_name(fdt,node,NULL),controller,(unsigned)pin);
			added++;
			break;
		}
	}
	return added;
}

static void spmi_add_power_button(aml_bytes*scope,const acpi_dt_context*context){
	aml_bytes device,resources,usages,package,elements,value;
	const void*fdt=context->fdt;
	const uint32_t*cells;
	int node,length;
	uint64_t code;
	uint16_t pin;
	uint32_t volume;
	for(node=fdt_next_node(fdt,-1,NULL);node>=0;node=fdt_next_node(fdt,node,NULL))
		if(acpi_dt_compatible_contains(fdt,node,BTNS_COMPATIBLE)&&acpi_dt_is_enabled(fdt,node))break;
	if(node<0)return;
	if(acpi_dt_get_integer(fdt,node,"linux,code",&code)||code!=BTNS_KEY_POWER){
		acpi_dt_warn("%s is not KEY_POWER; %s not published",fdt_get_name(fdt,node,NULL),BTNS_DEVICE_NAME);
		return;
	}
	cells=fdt_getprop(fdt,node,"interrupts",&length);
	if(
		!cells||length<(int)(BTNS_IRQ_CELLS*sizeof(uint32_t))||
		spmi_pmic_interrupt_pin(fdt,fdt32_to_cpu(cells[0]),fdt32_to_cpu(cells[1]),fdt32_to_cpu(cells[2]),&pin)
	){
		acpi_dt_warn("%s has no PM01 pin; %s not published",fdt_get_name(fdt,node,NULL),BTNS_DEVICE_NAME);
		return;
	}
	aml_bytes_init(&resources);
	aml_gen_rd_gpio_int(
		&resources,pin,AML_RD_GPIO_INT_EDGE|AML_RD_GPIO_INT_ACTIVE_BOTH|AML_RD_GPIO_INT_WAKE,
		AML_RD_GPIO_PULL_DOWN,DSDT_PMIC_GPIO_PATH,NULL,0
	);
	aml_bytes_init(&usages);
	spmi_add_button_usage(&usages,0,1,0,BTNS_USAGE_PAGE_DESKTOP,BTNS_USAGE_DEVICE_CONTROL);
	spmi_add_button_usage(&usages,1,0,1,BTNS_USAGE_PAGE_DESKTOP,BTNS_USAGE_POWER_DOWN);
	volume=spmi_add_volume_buttons(&resources,&usages,context,1);
	aml_bytes_init(&package);
	aml_gen_package(&package,2+volume,&usages);
	aml_bytes_free(&usages);
	aml_bytes_init(&elements);
	aml_gen_uuid(&elements,BTNS_DSD_UUID);
	aml_bytes_append_bytes(&elements,&package);
	aml_bytes_free(&package);
	aml_bytes_init(&value);
	aml_gen_package(&value,2,&elements);
	aml_bytes_free(&elements);
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",BTNS_HID);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_current_resources(&device,&resources);
	aml_gen_name_bytes(&device,"_DSD",&value);
	aml_gen_device(scope,BTNS_DEVICE_NAME,&device);
	acpi_dt_info(
		"%s is %s on PM01 pin %u (%s), %u volume keys",
		BTNS_DEVICE_NAME,BTNS_HID,(unsigned)pin,fdt_get_name(fdt,node,NULL),(unsigned)volume
	);
	aml_bytes_free(&device);
	aml_bytes_free(&value);
	aml_bytes_free(&resources);
}

static void spmi_add_pmic(aml_bytes*scope,acpi_dt_context*context,int node,const char*spmi_path){
	aml_bytes device,body,elements,pair,package;
	uint32_t slave_ids[PMIC_SLOT_COUNT];
	size_t count;
	int child;
	count=spmi_collect_slave_ids(context->fdt,node,slave_ids,ARRAY_SIZE(slave_ids));
	if(!count){
		acpi_dt_warn("no PMIC has a slave id; not published");
		return;
	}
	aml_bytes_init(&elements);
	aml_gen_integer(&elements,PMIC_SLOT_COUNT);
	for(size_t i=0;i<PMIC_SLOT_COUNT;i++){
		aml_bytes_init(&pair);
		aml_gen_integer(&pair,i<count?slave_ids[i]:PMIC_SLOT_ABSENT);
		aml_gen_integer(&pair,PMIC_SLOT_ABSENT);
		aml_gen_package(&elements,2,&pair);
		aml_bytes_free(&pair);
	}
	aml_bytes_init(&package);
	aml_gen_package(&package,PMIC_SLOT_COUNT+1,&elements);
	aml_bytes_free(&elements);
	aml_bytes_init(&body);
	aml_gen_return(&body,&package);
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(context->fdt,PMIC_HID).text);
	aml_gen_name_string8(&device,"_CID",PMIC_CID);
	aml_gen_name_integer(&device,"_UID",0);
	dsdt_add_dependency(&device,spmi_path);
	aml_gen_method(&device,"PMCF",0,false,&body);
	aml_gen_device(scope,PMIC_DEVICE_NAME,&device);
	fdt_for_each_subnode(child,context->fdt,node)
		if(acpi_dt_is_enabled(context->fdt,child))acpi_namespace_record(&context->namespace,child,DSDT_SYSTEM_BUS,PMIC_DEVICE_NAME);
	spmi_add_abd(scope,context->fdt);
	spmi_add_pmic_apps(scope,context->fdt);
	spmi_add_rtc(scope,context->fdt);
	if(spmi_add_pmic_gpio(scope,context->fdt,node,slave_ids,count))spmi_add_power_button(scope,context);
	acpi_dt_info("%s is %s, %u of %u slots used",PMIC_DEVICE_NAME,dsdt_soc_hid(context->fdt,PMIC_HID).text,(unsigned)count,PMIC_SLOT_COUNT);
	aml_bytes_free(&device);
	aml_bytes_free(&body);
	aml_bytes_free(&package);
}

static void spmi_begin(aml_bytes*scope,acpi_dt_context*context){
	spmi_services=context->services;
}

static void spmi_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	aml_bytes device,resources;
	char path[DSDT_MAX_TREE_PATH];
	uint64_t base,size;
	const void*fdt=context->fdt;
	/* The debug arbiter reaches the same PMICs over another path; it is no controller of its own. */
	if(acpi_dt_compatible_contains(fdt,node,"-debug"))return;
	if(index){
		acpi_dt_warn("%s is a second controller; only the first is published",fdt_get_name(fdt,node,NULL));
		return;
	}
	if(spmi_register_span(fdt,node,&base,&size)){
		acpi_dt_error("%s has no 32-bit register span; not published",fdt_get_name(fdt,node,NULL));
		return;
	}
	snprintf(path,sizeof(path),"%s.%s",DSDT_SYSTEM_BUS,SPMI_DEVICE_NAME);
	aml_bytes_init(&resources);
	aml_gen_rd_memory32_fixed(&resources,true,(uint32_t)base,(uint32_t)size);
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(fdt,SPMI_HID).text);
	aml_gen_name_string8(&device,"_CID",SPMI_CID);
	aml_gen_name_integer(&device,"_UID",1);
	dsdt_add_coherency(&device,fdt,node);
	aml_gen_current_resources(&device,&resources);
	if(spmi_add_conf(&device,context,node,base,size)){
		acpi_dt_error("%s has no usable configuration; not published",fdt_get_name(fdt,node,NULL));
		aml_bytes_free(&device);
		aml_bytes_free(&resources);
		return;
	}
	dsdt_add_tree_path(&device,fdt,node);
	aml_gen_device(scope,SPMI_DEVICE_NAME,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,SPMI_DEVICE_NAME);
	acpi_dt_info(
		"%s is %s (%s), 0x%llx+0x%llx",
		SPMI_DEVICE_NAME,dsdt_soc_hid(fdt,SPMI_HID).text,fdt_get_name(fdt,node,NULL),(unsigned long long)base,(unsigned long long)size
	);
	spmi_add_pmic(scope,context,node,path);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}


const driver_acpi_ops qcom_spmi_acpi={
	.dt_order=ACPI_DT_SPMI,
	#ifndef ACPI_DT_HOST
	.dt_services=spmi_services_init,
	#endif
	.dt_begin=spmi_begin,
	.dt_describe=spmi_add,
};
