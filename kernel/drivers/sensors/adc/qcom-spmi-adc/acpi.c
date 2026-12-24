/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* PMIC ADC5 Gen3 voltage ADCs (ADCn) and their die temperature zones (TZVn). */

#include<kernel/soc/qcom/acpi.h>
#include<stdio.h>
#include"adc-acpi.h"

#define ADC_DEVICE_PREFIX "ADC"
#define ADC_DEVICE_SHORT "AD"
#define ADC_HID "QCOMF10B"
#define ADC_CONFIG_NAME "ADCC"
#define ADC_STA_PRESENT 0x0F

#define ADC_SPB_DESCRIPTOR 0x8E
#define ADC_SPB_REVISION 0x01
#define ADC_SPB_BUS_TYPE_SPMI 0xC1
#define ADC_SPB_CONSUMER 0x02
#define ADC_SPB_TYPE_REVISION 0x01
#define ADC_SPB_FIXED_LENGTH 9

#define ADC_FULLSCALE_CODE 0x70E4
#define ADC_FULLSCALE_UV 1875000
#define ADC_FULLRATIOMETRIC_CODE 0x4000
#define ADC_GEN4_FULLRATIOMETRIC_CODE 0xFFFF
#define ADC_READ_TIMEOUT_US 500000
#define ADC_LDO_SETTLING_US 67
#define ADC_PMIC_INDEX 0

#define ADC_IRQ_CELLS 4
#define ADC_IRQ_TYPE_EDGE_MASK 0x3
#define ADC_IRQ_TYPE_EDGE_FALLING 0x2
#define ADC_IRQ_TYPE_LEVEL_LOW 0x8
#define ADC_IRQ_MODE_VENDOR_DATA 0x02

#define ADC_CHANNEL_MASK 0xFF
#define ADC_SID_SHIFT 8
#define ADC_SID_MASK 0xF
#define ADC_CHANNEL_DIE_TEMP 0x03
#define ADC_CHANNEL_THM_MIN 0x44
#define ADC_CHANNEL_THM_MAX 0x4D

#define ADC_CAL_RATIOMETRIC 1
#define ADC_CAL_ABSOLUTE 2
#define ADC_DECIMATION_MEDIUM 1
#define ADC_SCALE_MILLIVOLTS 0
#define ADC_SCALE_THERMISTOR 2
#define ADC_SCALE_INTERPOLATE_UV 4
#define ADC_THERMISTOR_PULL_UP 100000

#define ADC_TABLE_NONE "NULL"
#define ADC_TABLE_DIE_TEMP "DTTB"
#define ADC_TABLE_THERMISTOR "THTB"

#define ADC_GPIO_PLACEHOLDER_GPIO 4
#define ADC_GPIO_PLACEHOLDER_PMIC 0

#define ADC_MAX_CHANNELS 64

#define ADC_ZONE_PREFIX "TZV"
#define ADC_ZONE_SHORT "TV"
#define ADC_ZONE_HID_PREFIX "QCOMF"
#define ADC_ZONE_HID_BASE 0x160
#define ADC_ZONE_MAX 13
#define ADC_ZONE_PEP_PATH "\\_SB.PEP0"
#define ADC_ZONE_CHANNEL_NAME "ADCN"
#define ADC_ZONE_POLLING 100
#define ADC_ZONE_UNITS_NAME "ADCU"
#define ADC_ZONE_POLLED_NAME "ADCP"
#define ADC_ZONE_MILLI_DEGC 1000
#define ADC_ZONE_POLLED 1

static size_t adc_next_zone;

static const struct{
	int32_t microvolts;
	int32_t millidegrees;
}adc_die_temp_map[]={
	{857300,160000},
	{820100,140000},
	{782500,120000},
	{744600,100000},
	{706400,80000},
	{667900,60000},
	{629300,40000},
	{590500,20000},
	{551500,0},
	{512400,-20000},
	{473100,-40000},
	{433700,-60000},
};

/* The AMUX thermistor channels have a 100 kOhm pull-up to a 100 kOhm NTC (NTCG104EF104FB). */
static const struct{
	int32_t ohms;
	int32_t millidegrees;
}adc_thermistor_map[]={
	{4251000,-40000},
	{3004900,-35000},
	{2148900,-30000},
	{1553800,-25000},
	{1135300,-20000},
	{837800,-15000},
	{624100,-10000},
	{469100,-5000},
	{355600,0},
	{271800,5000},
	{209400,10000},
	{162500,15000},
	{127000,20000},
	{100000,25000},
	{79200,30000},
	{63200,35000},
	{50700,40000},
	{40900,45000},
	{33200,50000},
	{27100,55000},
	{22200,60000},
	{18300,65000},
	{15200,70000},
	{12600,75000},
	{10600,80000},
	{8890,85000},
	{7500,90000},
	{6360,95000},
	{5410,100000},
	{4620,105000},
	{3970,110000},
	{3420,115000},
	{2950,120000},
	{2560,125000},
};

static const uint32_t adc_settle_microseconds[]={
	0,100,200,300,400,500,600,700,800,900,
	1000,2000,4000,6000,8000,10000,16000,32000,64000,128000
};

static const uint32_t adc_average_samples[]={1,2,4,8,16};

static const uint32_t adc_decimations[]={85,340,1360};

static const uint8_t adc_gpio_placeholder[]={0xFE,0xFF};

static uint32_t adc_index_of(const uint32_t*values,size_t count,uint32_t value,uint32_t fallback){
	for(size_t i=0;i<count;i++)if(values[i]==value)return (uint32_t)i;
	return fallback;
}

static bool adc_get_u32(const void*fdt,int node,const char*name,size_t cell,uint32_t*value){
	int length;
	const uint32_t*cells=fdt_getprop(fdt,node,name,&length);
	if(!cells||length<(int)((cell+1)*sizeof(uint32_t)))return false;
	*value=fdt32_to_cpu(cells[cell]);
	return true;
}

static void adc_gen_section(aml_bytes*elements,const char*name,size_t count,const aml_bytes*content){
	aml_bytes members;
	aml_bytes_init(&members);
	aml_gen_string(&members,name);
	aml_gen_integer(&members,count);
	aml_bytes_append_bytes(&members,content);
	aml_gen_package(elements,3,&members);
	aml_bytes_free(&members);
}

static void adc_gen_integers(aml_bytes*package,const uint64_t*values,size_t count){
	aml_bytes members;
	aml_bytes_init(&members);
	for(size_t i=0;i<count;i++)aml_gen_integer(&members,values[i]);
	aml_gen_package(package,count,&members);
	aml_bytes_free(&members);
}

bool qcom_adc_acpi_gen_channel(aml_bytes*channels,const void*fdt,int child){
	aml_bytes members;
	bool gen4;
	const char*label;
	uint32_t reg,channel,value,numerator=1,denominator=1;
	uint32_t settle=0,average=0,decimation=ADC_DECIMATION_MEDIUM;
	uint32_t scaling=ADC_SCALE_MILLIVOLTS,calibration=ADC_CAL_ABSOLUTE,pull_up=0;
	const char*table=ADC_TABLE_NONE;
	if(!acpi_dt_is_enabled(fdt,child)||!adc_get_u32(fdt,child,"reg",0,&reg))return false;
	label=fdt_getprop(fdt,child,"label",NULL);
	if(!label)label=fdt_get_name(fdt,child,NULL);
	channel=reg&ADC_CHANNEL_MASK;
	if(channel>=ADC_CHANNEL_THM_MIN&&channel<=ADC_CHANNEL_THM_MAX){
		calibration=ADC_CAL_RATIOMETRIC;
		scaling=ADC_SCALE_THERMISTOR;
		pull_up=ADC_THERMISTOR_PULL_UP;
		table=ADC_TABLE_THERMISTOR;
	}else if(fdt_getprop(fdt,child,"qcom,ratiometric",NULL)){
		acpi_dt_warn("%s (0x%x) is ratiometric; not published",label,(unsigned)reg);
		return false;
	}
	adc_get_u32(fdt,child,"qcom,pre-scaling",0,&numerator);
	adc_get_u32(fdt,child,"qcom,pre-scaling",1,&denominator);
	if(!numerator||!denominator)numerator=denominator=1;
	if(adc_get_u32(fdt,child,"qcom,hw-settle-time",0,&value))
		settle=adc_index_of(adc_settle_microseconds,ARRAY_SIZE(adc_settle_microseconds),value,0);
	if(adc_get_u32(fdt,child,"qcom,avg-samples",0,&value))
		average=adc_index_of(adc_average_samples,ARRAY_SIZE(adc_average_samples),value,0);
	if(adc_get_u32(fdt,child,"qcom,decimation",0,&value))
		decimation=adc_index_of(adc_decimations,ARRAY_SIZE(adc_decimations),value,ADC_DECIMATION_MEDIUM);
	if(channel==ADC_CHANNEL_DIE_TEMP){
		scaling=ADC_SCALE_INTERPOLATE_UV;
		table=ADC_TABLE_DIE_TEMP;
	}
	aml_bytes_init(&members);
	aml_gen_string(&members,label);
	aml_gen_integer(&members,channel);
	aml_gen_integer(&members,settle);
	aml_gen_integer(&members,average);
	aml_gen_integer(&members,decimation);
	aml_gen_integer(&members,calibration);
	aml_gen_integer(&members,numerator);
	aml_gen_integer(&members,denominator);
	aml_gen_integer(&members,scaling);
	aml_gen_integer(&members,(reg>>ADC_SID_SHIFT)&ADC_SID_MASK);
	aml_gen_integer(&members,pull_up);
	aml_gen_string(&members,table);
	gen4=calibration==ADC_CAL_RATIOMETRIC&&fdt_getprop(fdt,child,"qcom,adc5-gen4",NULL);
	if(gen4)aml_gen_integer(&members,ADC_GEN4_FULLRATIOMETRIC_CODE);
	aml_gen_package(channels,gen4?13:12,&members);
	aml_bytes_free(&members);
	acpi_dt_info(
		"%s sid %u ch 0x%x scale %u/%u method %u",
		label,(unsigned)((reg>>ADC_SID_SHIFT)&ADC_SID_MASK),(unsigned)channel,
		(unsigned)numerator,(unsigned)denominator,(unsigned)scaling
	);
	return true;
}

static void adc_gen_die_temp_table(aml_bytes*elements){
	aml_bytes points,content;
	uint64_t pair[2];
	aml_bytes_init(&points);
	for(size_t i=0;i<ARRAY_SIZE(adc_die_temp_map);i++){
		/* Negative temperatures go out as their 32-bit two's complement. */
		pair[0]=(uint32_t)adc_die_temp_map[i].microvolts;
		pair[1]=(uint32_t)adc_die_temp_map[i].millidegrees;
		adc_gen_integers(&points,pair,ARRAY_SIZE(pair));
	}
	aml_bytes_init(&content);
	aml_gen_package(&content,ARRAY_SIZE(adc_die_temp_map),&points);
	adc_gen_section(elements,ADC_TABLE_DIE_TEMP,ARRAY_SIZE(adc_die_temp_map),&content);
	aml_bytes_free(&content);
	aml_bytes_free(&points);
}

static void adc_gen_thermistor_table(aml_bytes*elements){
	aml_bytes points,content;
	uint64_t pair[2];
	aml_bytes_init(&points);
	for(size_t i=0;i<ARRAY_SIZE(adc_thermistor_map);i++){
		pair[0]=(uint32_t)adc_thermistor_map[i].ohms;
		pair[1]=(uint32_t)adc_thermistor_map[i].millidegrees;
		adc_gen_integers(&points,pair,ARRAY_SIZE(pair));
	}
	aml_bytes_init(&content);
	aml_gen_package(&content,ARRAY_SIZE(adc_thermistor_map),&points);
	adc_gen_section(elements,ADC_TABLE_THERMISTOR,ARRAY_SIZE(adc_thermistor_map),&content);
	aml_bytes_free(&content);
	aml_bytes_free(&points);
}

static size_t adc_gen_config(aml_bytes*config,const void*fdt,int node,bool uses_interrupts){
	aml_bytes elements,content,channels,members;
	uint64_t values[8];
	size_t channel_count=0;
	int child;
	aml_bytes_init(&channels);
	fdt_for_each_subnode(child,fdt,node){
		if(channel_count>=ADC_MAX_CHANNELS)break;
		if(qcom_adc_acpi_gen_channel(&channels,fdt,child))channel_count++;
	}
	if(!channel_count){
		aml_bytes_free(&channels);
		return 0;
	}
	aml_bytes_init(&elements);
	values[0]=1;
	values[1]=0;
	aml_bytes_init(&content);
	adc_gen_integers(&content,values,2);
	adc_gen_section(&elements,"ADDV",1,&content);
	aml_bytes_free(&content);
	values[0]=uses_interrupts?1:0;
	values[1]=ADC_FULLSCALE_CODE;
	values[2]=ADC_FULLSCALE_UV;
	values[3]=ADC_FULLRATIOMETRIC_CODE;
	values[4]=ADC_READ_TIMEOUT_US;
	values[5]=ADC_LDO_SETTLING_US;
	values[6]=0;
	values[7]=ADC_PMIC_INDEX;
	aml_bytes_init(&content);
	adc_gen_integers(&content,values,8);
	adc_gen_section(&elements,"GENP",1,&content);
	aml_bytes_free(&content);
	aml_bytes_init(&members);
	aml_gen_integer(&members,ADC_GPIO_PLACEHOLDER_GPIO);
	aml_gen_integer(&members,ADC_GPIO_PLACEHOLDER_PMIC);
	aml_gen_buffer(&members,adc_gpio_placeholder,sizeof(adc_gpio_placeholder));
	aml_bytes_init(&content);
	aml_gen_package(&content,3,&members);
	aml_bytes_free(&members);
	aml_bytes_init(&members);
	aml_gen_package(&members,1,&content);
	aml_bytes_free(&content);
	adc_gen_section(&elements,"VGIO",1,&members);
	aml_bytes_free(&members);
	aml_bytes_init(&content);
	aml_gen_package(&content,channel_count,&channels);
	adc_gen_section(&elements,"CHAN",channel_count,&content);
	aml_bytes_free(&content);
	aml_bytes_free(&channels);
	adc_gen_die_temp_table(&elements);
	adc_gen_thermistor_table(&elements);
	aml_gen_package(config,6,&elements);
	aml_bytes_free(&elements);
	return channel_count;
}

/* SPMI connection: a GenericSerialBus descriptor of the vendor-defined SPMI type. */
static void adc_gen_spmi_connection(aml_bytes*resources,uint8_t slave_id,uint8_t peripheral,const char*controller){
	size_t name_size=strlen(controller)+1;
	uint16_t length=(uint16_t)(ADC_SPB_FIXED_LENGTH+name_size);
	aml_bytes_append_byte(resources,ADC_SPB_DESCRIPTOR);
	aml_bytes_append_byte(resources,(uint8_t)(length&0xFF));
	aml_bytes_append_byte(resources,(uint8_t)(length>>8));
	aml_bytes_append_byte(resources,ADC_SPB_REVISION);
	aml_bytes_append_byte(resources,0);
	aml_bytes_append_byte(resources,ADC_SPB_BUS_TYPE_SPMI);
	aml_bytes_append_byte(resources,ADC_SPB_CONSUMER);
	aml_bytes_append_byte(resources,slave_id);
	aml_bytes_append_byte(resources,peripheral);
	aml_bytes_append_byte(resources,ADC_SPB_TYPE_REVISION);
	aml_bytes_append_byte(resources,0);
	aml_bytes_append_byte(resources,0);
	aml_bytes_append(resources,controller,name_size);
}

static void adc_add_thermal_zones(aml_bytes*scope,const void*fdt,int node,const char*adc_path){
	const char*dependencies[2];
	aml_bytes zone;
	const char*label;
	char name[5],hid[9];
	uint32_t reg;
	int child;
	dependencies[0]=ADC_ZONE_PEP_PATH;
	dependencies[1]=adc_path;
	fdt_for_each_subnode(child,fdt,node){
		if(adc_next_zone>=ADC_ZONE_MAX){
			acpi_dt_warn("more than %u ADC thermal zones",ADC_ZONE_MAX);
			return;
		}
		if(!acpi_dt_is_enabled(fdt,child)||!adc_get_u32(fdt,child,"reg",0,&reg))continue;
		if((reg&ADC_CHANNEL_MASK)!=ADC_CHANNEL_DIE_TEMP)continue;
		if(fdt_getprop(fdt,child,"qcom,ratiometric",NULL))continue;
		label=fdt_getprop(fdt,child,"label",NULL);
		if(!label)label=fdt_get_name(fdt,child,NULL);
		if(!dsdt_device_name(name,ADC_ZONE_PREFIX,ADC_ZONE_SHORT,adc_next_zone))return;
		snprintf(hid,sizeof(hid),"%s%03X",ADC_ZONE_HID_PREFIX,(unsigned)(ADC_ZONE_HID_BASE+adc_next_zone));
		aml_bytes_init(&zone);
		aml_gen_name_string8(&zone,"_HID",dsdt_soc_hid(fdt,hid).text);
		aml_gen_name_integer(&zone,"_UID",adc_next_zone);
		dsdt_add_dependencies(&zone,dependencies,ARRAY_SIZE(dependencies));
		aml_gen_name_string8(&zone,ADC_ZONE_CHANNEL_NAME,label);
		aml_gen_name_integer(&zone,ADC_ZONE_UNITS_NAME,ADC_ZONE_MILLI_DEGC);
		aml_gen_name_integer(&zone,ADC_ZONE_POLLED_NAME,ADC_ZONE_POLLED);
		aml_gen_name_integer(&zone,"_TZP",ADC_ZONE_POLLING);
		aml_gen_thermal_zone(scope,name,&zone);
		aml_bytes_free(&zone);
		acpi_dt_info("%s is %s for %s",name,dsdt_soc_hid(fdt,hid).text,label);
		adc_next_zone++;
	}
}

static size_t adc_gen_interrupts(aml_bytes*resources,const void*fdt,int node,uint32_t slave_id,uint32_t peripheral){
	static const uint8_t vendor_data[]={ADC_IRQ_MODE_VENDOR_DATA};
	const uint32_t*cells;
	int length;
	uint16_t pin,flags;
	size_t count=0;
	cells=fdt_getprop(fdt,node,"interrupts",&length);
	if(!cells||length%(ADC_IRQ_CELLS*sizeof(uint32_t)))return 0;
	for(uint32_t i=0;i<length/(ADC_IRQ_CELLS*sizeof(uint32_t));i++){
		uint32_t type;
		if(fdt32_to_cpu(cells[i*ADC_IRQ_CELLS])!=slave_id||fdt32_to_cpu(cells[i*ADC_IRQ_CELLS+1])!=peripheral)continue;
		if(spmi_pmic_interrupt_pin(fdt,slave_id,peripheral,fdt32_to_cpu(cells[i*ADC_IRQ_CELLS+2]),&pin))continue;
		type=fdt32_to_cpu(cells[i*ADC_IRQ_CELLS+3]);
		flags=AML_RD_GPIO_INT_WAKE;
		if(type&ADC_IRQ_TYPE_EDGE_MASK)flags|=AML_RD_GPIO_INT_EDGE;
		if(type==ADC_IRQ_TYPE_EDGE_FALLING||type==ADC_IRQ_TYPE_LEVEL_LOW)flags|=AML_RD_GPIO_INT_ACTIVE_LOW;
		aml_gen_rd_gpio_int(
			resources,pin,flags,AML_RD_GPIO_PULL_UP,DSDT_PMIC_GPIO_PATH,vendor_data,sizeof(vendor_data)
		);
		acpi_dt_info("%s periph 0x%x is PM01 pin %u",fdt_get_name(fdt,node,NULL),(unsigned)peripheral,(unsigned)pin);
		count++;
	}
	return count;
}

static void adc_begin(aml_bytes*scope,acpi_dt_context*context){
	adc_next_zone=0;
}

static void adc_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	aml_bytes device,resources,config;
	const char*dependencies[2];
	const void*fdt=context->fdt;
	char name[5];
	int pmic,spmi;
	uint32_t reg,slave_id;
	size_t channels,interrupts;
	if(!acpi_dt_is_compatible(fdt,node,"qcom,spmi-adc5-gen3"))return;
	pmic=acpi_dt_parent(fdt,node);
	spmi=pmic>=0?acpi_dt_parent(fdt,pmic):-1;
	dependencies[0]=spmi>=0?acpi_namespace_lookup(&context->namespace,spmi):NULL;
	dependencies[1]=pmic>=0?acpi_namespace_lookup(&context->namespace,pmic):NULL;
	if(!dependencies[0]||!dependencies[1]){
		acpi_dt_warn("%s has no published SPMI/PMIC; not published",fdt_get_name(fdt,node,NULL));
		return;
	}
	if(!adc_get_u32(fdt,node,"reg",0,&reg)||!adc_get_u32(fdt,pmic,"reg",0,&slave_id)){
		acpi_dt_warn("%s has no reg; not published",fdt_get_name(fdt,node,NULL));
		return;
	}
	if(!dsdt_device_name(name,ADC_DEVICE_PREFIX,ADC_DEVICE_SHORT,index))return;
	aml_bytes_init(&resources);
	adc_gen_spmi_connection(&resources,(uint8_t)slave_id,(uint8_t)(reg>>8),dependencies[0]);
	interrupts=adc_gen_interrupts(&resources,fdt,node,slave_id,reg>>8);
	aml_bytes_init(&config);
	channels=adc_gen_config(&config,fdt,node,interrupts!=0);
	if(!channels){
		acpi_dt_warn("%s has no usable channel; not published",fdt_get_name(fdt,node,NULL));
		aml_bytes_free(&config);
		aml_bytes_free(&resources);
		return;
	}
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(fdt,ADC_HID).text);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",index);
	aml_gen_name_integer(&device,"_STA",ADC_STA_PRESENT);
	dsdt_add_dependencies(&device,dependencies,ARRAY_SIZE(dependencies));
	aml_gen_current_resources(&device,&resources);
	aml_gen_name_bytes(&device,ADC_CONFIG_NAME,&config);
	dsdt_add_tree_path(&device,fdt,node);
	aml_gen_device(scope,name,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,name);
	adc_add_thermal_zones(scope,fdt,node,acpi_namespace_lookup(&context->namespace,node));
	acpi_dt_info(
		"%s is %s (%s), sid %u periph 0x%x, %u channels",
		name,dsdt_soc_hid(fdt,ADC_HID).text,fdt_get_name(fdt,node,NULL),(unsigned)slave_id,(unsigned)(reg>>8),(unsigned)channels
	);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
	aml_bytes_free(&config);
}


const driver_acpi_ops qcom_adc_acpi={
	.dt_order=ACPI_DT_ADC,
	.dt_begin=adc_begin,
	.dt_describe=adc_add,
};
