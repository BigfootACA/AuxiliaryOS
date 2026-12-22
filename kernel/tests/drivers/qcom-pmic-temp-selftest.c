// SPDX-License-Identifier: LGPL-3.0-or-later
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/sensors/sensor.h>
#include<kernel/sensors/thermal.h>
#include<kernel/soc/spmi.h>
#include<kernel/tests/selftest.h>
#undef TAG
#define TAG "qcom-pmic-temp-test"
#include"qcom-pmic-fixture.h"
#include"../../drivers/thermal/qcom-spmi-temp-alarm/qcom-spmi-temp-alarm.h"
#include"../../drivers/thermal/core/thermal-core.h"

#define TM_BASE 0x6000U
#define TM_REG_DIG_MINOR 0x00U
#define TM_REG_DIG_MAJOR 0x01U
#define TM_REG_TYPE 0x04U
#define TM_REG_SUBTYPE 0x05U
#define TM_REG_STATUS 0x08U
#define TM_REG_IRQ_STATUS 0x10U
#define TM_REG_SHUTDOWN_CTRL1 0x40U
#define TM_REG_ALARM_CTRL 0x46U
#define TM_REG_DAC0 0x47U
#define TM_REG_LITE_CFG1 0x50U
#define TM_REG_LITE_CFG2 0x51U
#define TM_STATUS_GEN2_MASK 0x70U
#define TM_CTRL_RATE_25HZ 0x08U
#define TM_CTRL_OVERRIDE_STAGE2 0x40U
#define TM_ALARM_FORCE_ENABLE 0x80U
#define TM_INT_NODE 1U
#define ADC_PHANDLE 0x100U
#define MISSING_PHANDLE 0x101U

typedef struct temp_trip{
	int32_t temperature;
	const char*type;
}temp_trip;

typedef struct temp_adc_sim{
	int temperature;
	int error;
	unsigned channel;
	unsigned calls;
}temp_adc_sim;

static fdt tree;
static qcom_pmic_fixture*fixture;
static irq_domain*root;
static irq_chip temp_test_chip={.name="temp-test-intc"};
static temp_adc_sim adc_sim;
static struct sensor_device adc;
static device*adc_dev;
static unsigned passed,failed;

typedef struct temp_log_capture{
	const char*id;
	unsigned warnings;
	unsigned errors;
}temp_log_capture;

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
}

static bool capture_temp_log(log_level level,const char*str,size_t length,void*data){
	temp_log_capture*capture=data;
	(void)length;
	if(capture->id&&!strstr(str,capture->id))return true;
	if(level==LOG_WARNING)capture->warnings++;
	else if(level==LOG_ERROR||level<LOG_ERROR)capture->errors++;
	return true;
}

static uint16_t reg_addr(unsigned offset){
	return (uint16_t)(TM_BASE+offset);
}

static int fill8(unsigned offset,uint8_t value){
	uint16_t address=reg_addr(offset);
	return qcom_pmic_fixture_fill(fixture,0,address,&value,1);
}

static int read8(unsigned offset,uint8_t*value){
	return qcom_pmic_fixture_read(fixture,0,reg_addr(offset),value,1);
}

static uint8_t reg_at(unsigned offset){
	uint8_t value=0;
	(void)read8(offset,&value);
	return value;
}

static void clear_events(void){
	qcom_pmic_fixture_clear_events(fixture);
}

static unsigned writes_at(unsigned offset){
	uint16_t address=reg_addr(offset);
	unsigned count=0;
	for(size_t i=0;i<fixture->event_count;i++){
		qcom_pmic_fixture_event*event=&fixture->events[i];
		if(event->type==QCOM_PMIC_FIXTURE_WRITE&&event->address==address)count++;
	}
	return count;
}

static int fill_id(uint8_t type,uint8_t subtype,uint8_t major,uint8_t minor){
	if(fill8(TM_REG_DIG_MINOR,minor)||
		fill8(TM_REG_DIG_MAJOR,major)||
		fill8(TM_REG_TYPE,type)||
		fill8(TM_REG_SUBTYPE,subtype))return EIO;
	return 0;
}

static int add_node(const char*parent_name,const char*name,const char*compatible){
	int parent,node;
	if((parent=fdt_path_offset(tree,parent_name))<0)return parent;
	if((node=fdt_add_subnode(tree,parent,name))<0)return node;
	if(fdt_setprop_string(tree,node,"compatible",compatible))return -1;
	return node;
}

static int add_sensor(const char*name,uint32_t phandle,uint32_t irq,
	const char*compatible){
	int node;
	fdt32_t base=cpu_to_fdt32(TM_BASE);
	if((node=add_node("/spmi@0/pmic@0",name,compatible))<0)return node;
	if(fdt_setprop(tree,node,"reg",&base,sizeof(base))||
		fdt_setprop_u32(tree,node,"phandle",phandle)||
		fdt_setprop_u32(tree,node,"#thermal-sensor-cells",0)||
		fdt_setprop_u32(tree,node,"interrupt-parent",TM_INT_NODE)||
		fdt_setprop_u32(tree,node,"interrupts",irq))return -1;
	return node;
}

static int add_zone(const char*name,uint32_t sensor,const temp_trip*trips,unsigned count){
	int zones,zone,trips_node,trip;
	char child[16];
	if((zones=fdt_path_offset(tree,"/thermal-zones"))<0){
		if((zones=fdt_add_subnode(tree,0,"thermal-zones"))<0)return zones;
	}
	if((zone=fdt_add_subnode(tree,zones,name))<0)return zone;
	if(fdt_setprop_u32(tree,zone,"thermal-sensors",sensor))return -1;
	if(!count)return zone;
	if((trips_node=fdt_add_subnode(tree,zone,"trips"))<0)return trips_node;
	for(unsigned i=count;i>0;i--){
		unsigned index=i-1U;
		snprintf(child,sizeof(child),"trip@%u",index);
		if((trip=fdt_add_subnode(tree,trips_node,child))<0)return trip;
		if(trips[index].temperature!=INT32_MIN&&
			fdt_setprop_u32(tree,trip,"temperature",(uint32_t)trips[index].temperature))return -1;
		if(trips[index].type&&fdt_setprop_string(tree,trip,"type",trips[index].type))return -1;
	}
	return zone;
}

static int set_io_channel(int node,uint32_t phandle,uint32_t channel,bool named){
	fdt32_t cells[2]={cpu_to_fdt32(phandle),cpu_to_fdt32(channel)};
	if(fdt_setprop(tree,node,"io-channels",cells,sizeof(cells)))return -1;
	if(named&&fdt_setprop_string(tree,node,"io-channel-names","thermal"))return -1;
	return 0;
}

static int set_vadc(int node,uint32_t phandle,bool channel){
	if(fdt_setprop_u32(tree,node,"qcom,temp_alarm-vadc",phandle))return -1;
	if(channel&&fdt_setprop_u32(tree,node,"qcom,channel-num",1))return -1;
	return 0;
}

static int build_tree(void){
	static const struct{const char*name;uint32_t phandle,irq;}sensors[]={
		{"tm-gen1",0x201,0x40},{"tm-v0",0x202,0x41},
		{"tm-v1",0x203,0x42},{"tm-v2",0x204,0x43},
		{"tm-lite",0x205,0x44},{"tm-v0-req",0x206,0x45},
		{"tm-bad-type",0x207,0x46},{"tm-bad-subtype",0x208,0x47},
		{"tm-zone-v2",0x209,0x48},{"tm-zone-v2-bad",0x20a,0x49},
		{"tm-zone-v2-many",0x20b,0x4a},{"tm-zone-v2-notemp",0x20c,0x4b},
		{"tm-zone-lite",0x20d,0x4c},{"tm-zone-lite-bad",0x20e,0x4d},
		{"tm-zone-gen1",0x20f,0x4e},{"tm-zone-gen1-nc",0x210,0x4f},
		{"tm-adc",0x211,0x50},{"tm-adc-defer",0x212,0x51},
		{"tm-adc-noname",0x213,0x52},{"tm-vadc",0x214,0x53},
		{"tm-vadc-nochan",0x215,0x54},{"tm-vadc-defer",0x216,0x55},
		{"tm-irq",0x217,0x56},{"tm-qpnp",0x218,0x57},
		{"tm-qpnp-lite",0x219,0x58},
		{"tm-absent-type",0x21a,0x59},
		{"tm-absent-subtype",0x21b,0x5a},
		{"tm-error-major",0x21c,0x5b},
	};
	static const temp_trip v2_trips[]={
		{80000,"passive"},{120000,"passive"},{130000,"passive"},
	};
	static const temp_trip v2_bad[]={
		{80000,"passive"},{130000,"passive"},{120000,"passive"},
	};
	static const temp_trip v2_many[]={
		{80000,"passive"},{90000,"passive"},{100000,"passive"},{110000,"passive"},
	};
	static const temp_trip v2_notemp[]={{INT32_MIN,NULL}};
	static const temp_trip lite_trips[]={
		{130000,"passive"},{140000,"passive"},{160000,"critical"},
	};
	static const temp_trip lite_bad[]={
		{140000,"passive"},{145000,"passive"},{135000,"critical"},
	};
	static const temp_trip gen1_trips[]={
		{90000,"passive"},{110000,"critical"},{120000,"passive"},
	};
	static const temp_trip gen1_nc[]={
		{90000,"passive"},{110000,"passive"},{120000,"passive"},
	};
	static const temp_trip v0_trips[]={
		{90000,"passive"},{120000,"passive"},{130000,"critical"},
	};
	static const temp_trip v1_trips[]={
		{110000,"passive"},{120000,"passive"},{130000,"critical"},
	};
	static const temp_trip qpnp_trips[]={
		{110000,"passive"},{125000,"passive"},{135000,"critical"},
	};
	static const temp_trip qpnp_lite[]={
		{130000,"passive"},{140000,"passive"},{160000,"critical"},
	};
	int intc,controller,pmic,adc_node,r=EIO;
	if(!(tree=zalloc(32768)))return ENOMEM;
	if(fdt_create_empty_tree(tree,32768))goto out;
	if((intc=fdt_add_subnode(tree,0,"intc"))<0||
		fdt_setprop_string(tree,intc,"compatible","test,intc")||
		fdt_setprop(tree,intc,"interrupt-controller",NULL,0)||
		fdt_setprop_u32(tree,intc,"#interrupt-cells",1)||
		fdt_setprop_u32(tree,intc,"phandle",TM_INT_NODE))goto out;
	if((controller=fdt_add_subnode(tree,0,"spmi@0"))<0||
		fdt_setprop_u32(tree,controller,"#address-cells",1)||
		fdt_setprop_u32(tree,controller,"#size-cells",0))goto out;
	if((pmic=fdt_add_subnode(tree,controller,"pmic@0"))<0||
		fdt_setprop_u32(tree,pmic,"reg",0)||
		fdt_setprop_u32(tree,pmic,"#address-cells",1)||
		fdt_setprop_u32(tree,pmic,"#size-cells",0))goto out;
	if((adc_node=fdt_add_subnode(tree,0,"adc"))<0||
		fdt_setprop_u32(tree,adc_node,"phandle",ADC_PHANDLE)||
		fdt_setprop_u32(tree,adc_node,"#io-channel-cells",1))goto out;
	if((adc_node=fdt_add_subnode(tree,0,"adc-pending"))<0||
		fdt_setprop_u32(tree,adc_node,"phandle",MISSING_PHANDLE)||
		fdt_setprop_u32(tree,adc_node,"#io-channel-cells",1))goto out;
	for(size_t i=0;i<sizeof(sensors)/sizeof(*sensors);i++){
		const char*compatible=
			(!strncmp(sensors[i].name,"tm-qpnp",7))?
			"qcom,qpnp-temp-alarm":"qcom,spmi-temp-alarm";
		if(add_sensor(sensors[i].name,sensors[i].phandle,sensors[i].irq,
			compatible)<0)goto out;
	}
	if(set_io_channel(fdt_path_offset(tree,"/spmi@0/pmic@0/tm-adc"),ADC_PHANDLE,1,true)||
		set_io_channel(fdt_path_offset(tree,"/spmi@0/pmic@0/tm-adc-defer"),MISSING_PHANDLE,0,true)||
		set_io_channel(fdt_path_offset(tree,"/spmi@0/pmic@0/tm-adc-noname"),ADC_PHANDLE,0,false)||
		set_vadc(fdt_path_offset(tree,"/spmi@0/pmic@0/tm-vadc"),ADC_PHANDLE,true)||
		set_vadc(fdt_path_offset(tree,"/spmi@0/pmic@0/tm-vadc-nochan"),ADC_PHANDLE,false)||
		set_vadc(fdt_path_offset(tree,"/spmi@0/pmic@0/tm-vadc-defer"),MISSING_PHANDLE,true))goto out;
	if(add_zone("zone-v2",0x209,v2_trips,3)<0||
		add_zone("zone-v2-bad",0x20a,v2_bad,3)<0||
		add_zone("zone-v2-many",0x20b,v2_many,4)<0||
		add_zone("zone-v2-notemp",0x20c,v2_notemp,1)<0||
		add_zone("zone-lite",0x20d,lite_trips,3)<0||
		add_zone("zone-lite-bad",0x20e,lite_bad,3)<0||
		add_zone("zone-gen1",0x20f,gen1_trips,3)<0||
		add_zone("zone-gen1-nc",0x210,gen1_nc,3)<0||
		add_zone("zone-v0",0x202,v0_trips,3)<0||
		add_zone("zone-v1",0x203,v1_trips,3)<0||
		add_zone("zone-qpnp",0x218,qpnp_trips,3)<0||
		add_zone("zone-qpnp-lite",0x219,qpnp_lite,3)<0)goto out;
	r=0;
out:
	return r;
}

static int sensor_path(const char*name){
	char path[96];
	snprintf(path,sizeof(path),"/spmi@0/pmic@0/%s",name);
	return fdt_path_offset(tree,path);
}

static device*new_dev(int node,const driver*drv,const char*id){
	of_match*match=NULL;
	device*dev;
	if(!driver_find_by_node(tree,node,&match))return NULL;
	if(!(dev=device_create_by_driver(drv)))return NULL;
	dev->of=(of_node){.fdt=&tree,.node=node,.match=match};
	dev->status=DEVICE_PROBING;
	snprintf(dev->id,sizeof(dev->id),"%s",id);
	return dev;
}

static int drop_dev(device*dev,const driver*drv,bool started){
	int r=0;
	if(!dev)return 0;
	if(started&&drv->remove)r=drv->remove(dev);
	free(dev->data);
	free(dev);
	return r;
}

static int chip_setup(qpnp_tm_chip*chip,device*dev,const char*name){
	int node;
	memzero(chip,sizeof(*chip));
	memzero(dev,sizeof(*dev));
	if((node=sensor_path(name))<0)return node;
	dev->of=(of_node){.fdt=&tree,.node=node};
	snprintf(dev->id,sizeof(dev->id),"%s",name);
	chip->dev=dev;
	chip->base=TM_BASE;
	spinlock_init(&chip->lock);
	return spmi_device_init(dev,&chip->spmi);
}

static int temp_read(qpnp_tm_chip*chip,int*value){
	thermal_device thermal={.private=chip,.ops=&qpnp_tm_ops,.channels=1};
	return qpnp_tm_ops.get_temp(&thermal,0,value);
}

static int trip_write(qpnp_tm_chip*chip,unsigned channel,int value){
	thermal_device thermal={.private=chip,.ops=&qpnp_tm_ops,.channels=1};
	return qpnp_tm_ops.set_high_trip(&thermal,channel,value);
}

static int sim_read_processed(struct sensor_device*dev,unsigned channel,int64_t*value){
	temp_adc_sim*sim=dev?dev->private:NULL;
	if(!sim||!value)return EINVAL;
	sim->calls++,sim->channel=channel;
	if(sim->error)return sim->error;
	*value=(int64_t)sim->temperature*1000;
	return 0;
}

static const struct sensor_ops sim_adc_ops={.read=sim_read_processed};

static const struct sensor_channel_spec sim_adc_channels[]={
	{.type=SENSOR_TYPE_TEMPERATURE,.flags=SENSOR_CH_PROCESSED,.scale={1,1}},
	{.type=SENSOR_TYPE_TEMPERATURE,.index=1,.flags=SENSOR_CH_PROCESSED,.scale={1,1}},
};

static driver adc_test_driver={
	.id="temp-alarm-adc-test",
	.name="temp alarm test ADC provider",
};

static int adc_provider_start(void){
	int node;
	if((node=fdt_path_offset(tree,"/adc"))<0)return node;
	if(!(adc_dev=device_create_by_driver(&adc_test_driver)))return ENOMEM;
	adc_dev->of=(of_node){.fdt=&tree,.node=node};
	snprintf(adc_dev->id,sizeof(adc_dev->id),"temp-alarm-adc-dev");
	if(device_register(drv_system,adc_dev)!=0)return EIO;
	adc_dev->status=DEVICE_STARTED;
	adc=(struct sensor_device){
		.name="temp-alarm-adc",.dev=adc_dev,.ops=&sim_adc_ops,
		.private=&adc_sim,.channels=sim_adc_channels,.nchannels=ARRAY_SIZE(sim_adc_channels),
		.class=SENSOR_CLASS_THERMAL,
	};
	return sensor_device_register(&adc);
}

static void adc_provider_stop(void){
	sensor_device_unregister(&adc);
	if(!adc_dev)return;
	(void)device_unregister(adc_dev);
	free(adc_dev->data);
	free(adc_dev);
	adc_dev=NULL;
}

static const driver*tm_driver;

static bool irq_has_action(unsigned irq){
	irq_stat stat;
	unsigned cursor=0;
	while(irq_stat_next(&cursor,&stat))
		if(stat.irq==irq)return true;
	return false;
}

static bool dev_irq_active(device*dev){
	unsigned irq=0;
	irq_type type;
	if(!dev||of_irq_get(&dev->of,0,&irq,&type)!=0)return false;
	return irq_has_action(irq);
}

static int tm_defaults(uint8_t type,uint8_t subtype,uint8_t major,uint8_t minor){
	if(fill_id(type,subtype,major,minor)||fill8(TM_REG_STATUS,0)||
		fill8(TM_REG_SHUTDOWN_CTRL1,0)||fill8(TM_REG_ALARM_CTRL,0)||
		fill8(TM_REG_DAC0,0)||fill8(TM_REG_DAC0+1U,0)||
		fill8(TM_REG_DAC0+2U,0)||fill8(TM_REG_LITE_CFG1,0)||
		fill8(TM_REG_LITE_CFG2,0)||fill8(TM_REG_IRQ_STATUS,0))return EIO;
	clear_events();
	return 0;
}

static int test_kinds(void){
	qpnp_tm_chip chip;
	device dev;
	int t=0,r=EIO;
	if(fill_id(9,8,0,0)||fill8(TM_REG_STATUS,1)||
		fill8(TM_REG_SHUTDOWN_CTRL1,1)||chip_setup(&chip,&dev,"tm-gen1"))goto out;
	check(qpnp_tm_identify(&chip)==0&&chip.kind==QPNP_TM_GEN1&&
		!chip.require_stage2_shutdown,"identify a GEN1 temperature alarm");
	check(qpnp_tm_threshold_init(&chip)==0&&
		chip.thresholds[0]==110000&&chip.thresholds[1]==130000&&
		chip.thresholds[2]==150000&&chip.stage==1&&
		chip.temperature==110000,"read the GEN1 threshold bank and stage");
	chip.initialized=true;
	check(temp_read(&chip,&t)==0&&t==110000,
		"report the GEN1 stage temperature");
	if(fill8(TM_REG_STATUS,0))goto out;
	check(temp_read(&chip,&t)==0&&t==108000,
		"apply the decreasing-stage hysteresis");
	if(fill8(TM_REG_STATUS,2))goto out;
	check(temp_read(&chip,&t)==0&&t==132000,
		"apply the increasing-stage hysteresis");
	check(temp_read(&chip,&t)==0&&t==132000,
		"hold the temperature inside one stage");

	if(fill_id(9,9,0,1)||fill8(TM_REG_STATUS,0x40)||
		fill8(TM_REG_SHUTDOWN_CTRL1,0)||chip_setup(&chip,&dev,"tm-v0"))goto out;
	check(qpnp_tm_identify(&chip)==0&&chip.kind==QPNP_TM_GEN2_V0&&
		chip.require_stage2_shutdown,
		"keep stage 2 shutdown for a gen2 rev 0.1 alarm");
	check(qpnp_tm_threshold_init(&chip)==0&&
		chip.thresholds[0]==105000&&chip.stage==2&&
		chip.temperature==125000,
		"map the gen2 alarm state to a GEN1 stage");
	chip.initialized=true;
	if(fill8(TM_REG_STATUS,0x70))goto out;
	check(temp_read(&chip,&t)==0&&t==147000,
		"decode the gen2 state 7 as stage 3");
	if(fill8(TM_REG_STATUS,0))goto out;
	check(temp_read(&chip,&t)==0&&t==103000,
		"return to stage 0 through hysteresis");

	if(fill_id(9,9,1,2)||fill8(TM_REG_STATUS,0)||
		fill8(TM_REG_SHUTDOWN_CTRL1,2)||chip_setup(&chip,&dev,"tm-v1"))goto out;
	check(qpnp_tm_identify(&chip)==0&&chip.kind==QPNP_TM_GEN2_V1&&
		!chip.require_stage2_shutdown,"identify a gen2 rev 1.2 alarm");
	check(qpnp_tm_threshold_init(&chip)==0&&
		chip.thresholds[0]==100000&&chip.thresholds[1]==120000&&
		chip.thresholds[2]==150000&&chip.stage==0&&
		chip.temperature==37000,"use the rev 1 threshold map");
	chip.initialized=true;
	check(temp_read(&chip,&t)==0&&t==37000,
		"report the default temperature in stage 0");
	if(fill8(TM_REG_STATUS,0x30))goto out;
	check(temp_read(&chip,&t)==0&&t==122000,
		"decode the gen2 state 3 as stage 2");
	if(fill8(TM_REG_STATUS,0x10))goto out;
	check(temp_read(&chip,&t)==0&&t==118000,
		"decode the gen2 state 1 as stage 1");

	if(fill_id(9,9,2,0)||fill8(TM_REG_STATUS,0x40)||
		fill8(TM_REG_DAC0,0)||fill8(TM_REG_DAC0+1U,8)||
		fill8(TM_REG_DAC0+2U,16)||chip_setup(&chip,&dev,"tm-v2"))goto out;
	check(qpnp_tm_identify(&chip)==0&&chip.kind==QPNP_TM_GEN2_V2,
		"identify a gen2 rev 2 alarm");
	check(qpnp_tm_threshold_init(&chip)==0&&
		chip.thresholds[0]==80000&&chip.thresholds[1]==85000&&
		chip.thresholds[2]==90000&&chip.stage==2&&
		chip.temperature==85000,"read the gen2 DAC stage thresholds");
	chip.initialized=true;
	if(fill8(TM_REG_STATUS,0x20))goto out;
	check(temp_read(&chip,&t)==0&&t==83000,
		"decode a gen2 rev 2 stage change");
	if(fill8(TM_REG_STATUS,0))goto out;
	check(temp_read(&chip,&t)==0&&t==78000,
		"return a gen2 rev 2 part to stage 0");
	if(fill_id(9,9,3,0)||chip_setup(&chip,&dev,"tm-v2"))goto out;
	check(qpnp_tm_identify(&chip)==0&&chip.kind==QPNP_TM_GEN2_V2,
		"treat gen2 revisions after 2.0 as rev 2");

	if(fill_id(9,0xc0,0,0)||fill8(TM_REG_STATUS,0)||
		fill8(TM_REG_IRQ_STATUS,0)||fill8(TM_REG_LITE_CFG1,0x04)||
		fill8(TM_REG_LITE_CFG2,0x0c)||chip_setup(&chip,&dev,"tm-lite"))goto out;
	check(qpnp_tm_identify(&chip)==0&&chip.kind==QPNP_TM_LITE,
		"identify a temperature alarm lite part");
	check(qpnp_tm_threshold_init(&chip)==0&&
		chip.thresholds[0]==125000&&chip.thresholds[2]==175000&&
		chip.stage==0&&chip.temperature==37000,
		"read the lite warning and shutdown thresholds");
	chip.initialized=true;
	if(fill8(TM_REG_IRQ_STATUS,1))goto out;
	check(temp_read(&chip,&t)==0&&t==127000,
		"report the lite warning stage");
	if(fill8(TM_REG_IRQ_STATUS,0))goto out;
	check(temp_read(&chip,&t)==0&&t==123000,
		"clear the lite warning stage");

	if(fill_id(0x0a,8,0,0)||chip_setup(&chip,&dev,"tm-bad-type"))goto out;
	chip.kind=QPNP_TM_LITE;
	check(qpnp_tm_identify(&chip)==ENODEV&&chip.kind==QPNP_TM_LITE,
		"reject an unknown alarm type");
	if(fill_id(9,0x55,0,0)||chip_setup(&chip,&dev,"tm-bad-subtype"))goto out;
	chip.kind=QPNP_TM_LITE;
	check(qpnp_tm_identify(&chip)==ENODEV&&chip.kind==QPNP_TM_LITE,
		"reject an unknown alarm subtype");
	r=0;
out:
	return r;
}

static int test_trip_clamp(void){
	qpnp_tm_chip chip;
	device dev;
	int t=0,r=EIO;
	if(fill_id(9,8,0,0)||fill8(TM_REG_STATUS,0)||
		fill8(TM_REG_SHUTDOWN_CTRL1,0)||
		chip_setup(&chip,&dev,"tm-gen1"))goto out;
	if(qpnp_tm_identify(&chip))goto out;
	if(qpnp_tm_threshold_init(&chip))goto out;
	chip.initialized=true;
	check(trip_write(&chip,0,130000)==0&&
		reg_at(TM_REG_SHUTDOWN_CTRL1)==
		(TM_CTRL_RATE_25HZ|TM_CTRL_OVERRIDE_STAGE2|1),
		"clamp a critical trip to this stage 2 threshold");
	check(chip.thresholds[0]==110000&&chip.thresholds[2]==150000,
		"publish the clamped GEN1 thresholds");
	check(trip_write(&chip,0,124000)==0&&
		reg_at(TM_REG_SHUTDOWN_CTRL1)==TM_CTRL_RATE_25HZ,
		"clamp a critical trip below the lowest stage");
	check(trip_write(&chip,0,125000)==0&&
		reg_at(TM_REG_SHUTDOWN_CTRL1)==
		(TM_CTRL_RATE_25HZ|TM_CTRL_OVERRIDE_STAGE2),
		"allow disabling stage 2 shutdown at the lowest threshold");
	check(trip_write(&chip,0,139999)==0&&
		reg_at(TM_REG_SHUTDOWN_CTRL1)==
		(TM_CTRL_RATE_25HZ|TM_CTRL_OVERRIDE_STAGE2|3),
		"clamp a critical trip just below the highest stage");
	check(trip_write(&chip,0,140000)==0&&
		reg_at(TM_REG_SHUTDOWN_CTRL1)==
		(TM_CTRL_RATE_25HZ|TM_CTRL_OVERRIDE_STAGE2|3),
		"clamp a critical trip at the highest stage");
	check(trip_write(&chip,0,140001)==0&&
		reg_at(TM_REG_SHUTDOWN_CTRL1)==(TM_CTRL_RATE_25HZ|3),
		"keep stage 2 shutdown without an ADC above the limit");
	check(trip_write(&chip,0,200000)==0&&
		reg_at(TM_REG_SHUTDOWN_CTRL1)==(TM_CTRL_RATE_25HZ|3),
		"keep stage 2 shutdown for a far out-of-range trip");
	check(trip_write(&chip,0,INT_MIN)==0&&
		reg_at(TM_REG_SHUTDOWN_CTRL1)==TM_CTRL_RATE_25HZ,
		"restore the default bank for an invalid critical trip");
	clear_events();
	check(trip_write(&chip,0,INT_MAX)==ENOTSUP&&
		writes_at(TM_REG_SHUTDOWN_CTRL1)==0,
		"reject an infinite critical trip without writing");
	check(trip_write(&chip,1,130000)==EINVAL,
		"reject a second thermal channel");
	chip.initialized=true;
	if(fill8(TM_REG_STATUS,1))goto out;
	check(temp_read(&chip,&t)==0&&t==107000,
		"report the clamped stage temperature");

	if(fill_id(9,9,0,1)||fill8(TM_REG_STATUS,0)||
		fill8(TM_REG_SHUTDOWN_CTRL1,1)||
		chip_setup(&chip,&dev,"tm-v0-req"))goto out;
	check(qpnp_tm_identify(&chip)==0&&chip.require_stage2_shutdown,
		"flag a gen2 rev 0.1 stage 2 shutdown");
	if(qpnp_tm_threshold_init(&chip))goto out;
	check(trip_write(&chip,0,130000)==0&&
		reg_at(TM_REG_SHUTDOWN_CTRL1)==(TM_CTRL_RATE_25HZ|1),
		"keep stage 2 shutdown on a flagged revision");
	check(trip_write(&chip,0,140000)==0&&
		reg_at(TM_REG_SHUTDOWN_CTRL1)==(TM_CTRL_RATE_25HZ|3),
		"never override a flagged stage 2 shutdown");
	check(trip_write(&chip,0,140001)==0&&
		reg_at(TM_REG_SHUTDOWN_CTRL1)==(TM_CTRL_RATE_25HZ|3),
		"leave a flagged stage 2 shutdown above the limit");

	if(fill_id(9,9,2,0)||fill8(TM_REG_STATUS,0)||
		fill8(TM_REG_DAC0,0)||fill8(TM_REG_DAC0+1U,64)||
		fill8(TM_REG_DAC0+2U,80)||chip_setup(&chip,&dev,"tm-v2"))goto out;
	check(qpnp_tm_identify(&chip)==0,"identify a gen2 rev 2 alarm for trips");
	if(qpnp_tm_threshold_init(&chip))goto out;
	check(trip_write(&chip,0,119375)==0&&reg_at(TM_REG_DAC0)==63&&
		chip.thresholds[0]==119375,"program the highest DAC trip");
	check(trip_write(&chip,0,119376)==EINVAL,
		"reject a DAC trip above the register range");
	check(trip_write(&chip,0,120000)==EINVAL,
		"reject a DAC trip at the next stage threshold");
	check(trip_write(&chip,0,79999)==EINVAL,
		"reject a DAC trip below the register range");
	check(trip_write(&chip,0,85000)==0&&reg_at(TM_REG_DAC0)==8&&
		chip.thresholds[0]==85000&&reg_at(TM_REG_DAC0+1U)==64&&
		reg_at(TM_REG_DAC0+2U)==80,
		"program only the first DAC stage trip");

	if(fill_id(9,0xc0,0,0)||fill8(TM_REG_STATUS,0)||
		fill8(TM_REG_IRQ_STATUS,0)||fill8(TM_REG_LITE_CFG1,0x04)||
		fill8(TM_REG_LITE_CFG2,0x08)||chip_setup(&chip,&dev,"tm-lite"))goto out;
	check(qpnp_tm_identify(&chip)==0,"identify a lite alarm for trips");
	if(qpnp_tm_threshold_init(&chip))goto out;
	clear_events();
	check(trip_write(&chip,0,130000)==0&&writes_at(TM_REG_LITE_CFG1)==0,
		"keep an unchanged lite warning threshold");
	check(trip_write(&chip,0,135000)==0&&
		reg_at(TM_REG_LITE_CFG1)==0x08&&chip.thresholds[0]==135000,
		"raise the lite warning threshold");
	check(trip_write(&chip,0,114000)==EINVAL,
		"reject a lite warning trip below the range");
	check(trip_write(&chip,0,146000)==EINVAL,
		"reject a lite warning trip above the range");
	check(trip_write(&chip,0,160000)==EINVAL,
		"reject a lite warning trip at the shutdown threshold");
	check(trip_write(&chip,0,145000)==0&&
		reg_at(TM_REG_LITE_CFG1)==0x0c&&chip.thresholds[0]==145000,
		"round the lite warning trip down to the map");
	r=0;
out:
	return r;
}

typedef struct tm_expect{
	unsigned offset;
	uint8_t value;
}tm_expect;

static bool probe_writes_equal(const tm_expect*expected,unsigned count){
	unsigned seen=0;
	for(size_t i=0;i<fixture->event_count;i++){
		qcom_pmic_fixture_event*event=&fixture->events[i];
		if(event->type!=QCOM_PMIC_FIXTURE_WRITE)continue;
		if(seen>=count||event->length!=1||
			event->address!=reg_addr(expected[seen].offset)||
			reg_at(expected[seen].offset)!=expected[seen].value)return false;
		seen++;
	}
	return seen==count;
}

static int test_trip_sequences(void){
	static const tm_expect gen1[]={
		{TM_REG_SHUTDOWN_CTRL1,0x08},{TM_REG_ALARM_CTRL,0x80},
	};
	static const tm_expect gen1_nc[]={
		{TM_REG_SHUTDOWN_CTRL1,0x08},{TM_REG_ALARM_CTRL,0x80},
	};
	static const tm_expect v0[]={
		{TM_REG_SHUTDOWN_CTRL1,0x09},{TM_REG_ALARM_CTRL,0x80},
	};
	static const tm_expect v1[]={
		{TM_REG_SHUTDOWN_CTRL1,0x0b},{TM_REG_ALARM_CTRL,0x80},
	};
	static const tm_expect qpnp[]={
		{TM_REG_SHUTDOWN_CTRL1,0x4a},{TM_REG_ALARM_CTRL,0x80},
	};
	static const tm_expect v2[]={
		{TM_REG_DAC0,0},{TM_REG_DAC0+1U,0x40},
		{TM_REG_DAC0+2U,0x50},{TM_REG_ALARM_CTRL,0x80},
	};
	static const tm_expect lite[]={
		{TM_REG_LITE_CFG1,0x04},{TM_REG_LITE_CFG2,0x08},
		{TM_REG_ALARM_CTRL,0x80},
	};
	static const struct{
		const char*name;
		uint8_t subtype,major,minor;
		const tm_expect*expected;
		unsigned count;
		const char*what;
	}cases[]={
		{"tm-zone-gen1",8,0,0,gen1,ARRAY_SIZE(gen1),
		 "match the mainline GEN1 critical trip writes"},
		{"tm-zone-gen1-nc",8,0,0,gen1_nc,ARRAY_SIZE(gen1_nc),
		 "match the mainline GEN1 default bank writes"},
		{"tm-v0",9,0,1,v0,ARRAY_SIZE(v0),
		 "match the mainline gen2 rev 0.1 stage 2 writes"},
		{"tm-v1",9,1,0,v1,ARRAY_SIZE(v1),
		 "match the mainline gen2 rev 1 above-range trip writes"},
		{"tm-zone-v2",9,2,0,v2,ARRAY_SIZE(v2),
		 "match the mainline gen2 rev 2 DAC trip writes"},
		{"tm-zone-lite",0xc0,0,0,lite,ARRAY_SIZE(lite),
		 "match the mainline lite threshold writes"},
		{"tm-qpnp",8,0,0,qpnp,ARRAY_SIZE(qpnp),
		 "match downstream temp-alarm critical trip writes"},
		{"tm-qpnp-lite",0xc0,0,0,lite,ARRAY_SIZE(lite),
		 "match downstream lite temp-alarm threshold writes"},
	};
	device*dev=NULL;
	int r=EIO;
	for(size_t i=0;i<ARRAY_SIZE(cases);i++){
		if(tm_defaults(9,cases[i].subtype,cases[i].major,
			cases[i].minor))goto out;
		if(!(dev=new_dev(sensor_path(cases[i].name),tm_driver,
			cases[i].name)))goto out;
		check(tm_driver->probe(dev)==0,cases[i].what);
		check(probe_writes_equal(cases[i].expected,cases[i].count),
			"write only the Linux trip registers during probe");
		drop_dev(dev,tm_driver,true),dev=NULL;
	}
	r=0;
out:
	if(dev)drop_dev(dev,tm_driver,false);
	return r;
}

static int test_probe_v2(void){
	qpnp_tm_chip*chip;
	device*dev=NULL;
	int r=EIO;
	if(tm_defaults(9,9,2,0))goto out;
	if(!(dev=new_dev(sensor_path("tm-zone-v2"),tm_driver,"tm-zone-v2")))goto out;
	check(tm_driver->probe(dev)==0,
		"configure a gen2 rev 2 alarm from DT trips");
	chip=dev->data;
	check(chip->kind==QPNP_TM_GEN2_V2&&chip->thresholds[0]==80000&&
		chip->thresholds[1]==120000&&chip->thresholds[2]==130000,
		"apply the DT DAC stage trips");
	check(reg_at(TM_REG_DAC0)==0&&reg_at(TM_REG_DAC0+1U)==64&&
		reg_at(TM_REG_DAC0+2U)==80,"encode the DAC stage trips");
	check(reg_at(TM_REG_ALARM_CTRL)==TM_ALARM_FORCE_ENABLE,
		"force enable the alarm after configuring trips");
	check(writes_at(TM_REG_SHUTDOWN_CTRL1)==0,
		"leave the shutdown control untouched on gen2 rev 2");
	check(trip_write(chip,0,85000)==0&&reg_at(TM_REG_DAC0)==8&&
		chip->thresholds[0]==85000&&reg_at(TM_REG_DAC0+1U)==64,
		"reprogram only the first DAC stage");
	clear_events();
	check(drop_dev(dev,tm_driver,true)==0&&
		writes_at(TM_REG_ALARM_CTRL)==0,
		"leave the alarm protection enabled on remove");
	dev=NULL;
	r=0;
out:
	if(dev)drop_dev(dev,tm_driver,false);
	return r;
}

static int test_probe_failures(void){
	device*dev=NULL;
	int r=EIO;
	if(tm_defaults(9,9,2,0))goto out;
	if(!(dev=new_dev(sensor_path("tm-zone-v2-bad"),tm_driver,"tm-zone-v2-bad")))goto out;
	check(tm_driver->probe(dev)==EINVAL,
		"reject decreasing gen2 DAC trips");
	drop_dev(dev,tm_driver,false),dev=NULL;
	if(tm_defaults(9,9,2,0))goto out;
	if(!(dev=new_dev(sensor_path("tm-zone-v2-many"),tm_driver,"tm-zone-v2-many")))goto out;
	check(tm_driver->probe(dev)==E2BIG,
		"reject more DAC trips than stages");
	drop_dev(dev,tm_driver,false),dev=NULL;
	if(tm_defaults(9,9,2,0))goto out;
	if(!(dev=new_dev(sensor_path("tm-zone-v2-notemp"),tm_driver,"tm-zone-v2-notemp")))goto out;
	check(tm_driver->probe(dev)==EINVAL,
		"reject a trip without a temperature");
	drop_dev(dev,tm_driver,false),dev=NULL;
	if(tm_defaults(9,0xc0,0,0))goto out;
	if(!(dev=new_dev(sensor_path("tm-zone-lite-bad"),tm_driver,"tm-zone-lite-bad")))goto out;
	check(tm_driver->probe(dev)==EINVAL,
		"reject a lite warning at the shutdown threshold");
	drop_dev(dev,tm_driver,false),dev=NULL;
	r=0;
out:
	if(dev)drop_dev(dev,tm_driver,false);
	return r;
}

static int test_probe_gen1(void){
	qpnp_tm_chip*chip;
	device*dev=NULL;
	int r=EIO;
	if(tm_defaults(9,8,0,0))goto out;
	if(!(dev=new_dev(sensor_path("tm-zone-gen1"),tm_driver,"tm-zone-gen1")))goto out;
	check(tm_driver->probe(dev)==0,
		"configure a GEN1 alarm from a critical trip");
	chip=dev->data;
	check(chip->thresholds[0]==105000&&chip->thresholds[1]==125000&&
		chip->thresholds[2]==145000,"apply the critical GEN1 threshold bank");
	check(reg_at(TM_REG_SHUTDOWN_CTRL1)==TM_CTRL_RATE_25HZ,
		"keep stage 2 shutdown below the lowest critical trip");
	check(reg_at(TM_REG_ALARM_CTRL)==TM_ALARM_FORCE_ENABLE,
		"force enable the GEN1 alarm");
	check(dev_irq_active(dev),"register the GEN1 alarm IRQ");
	clear_events();
	check(drop_dev(dev,tm_driver,true)==0&&
		writes_at(TM_REG_ALARM_CTRL)==0,
		"leave the GEN1 alarm enabled on remove");
	dev=NULL;
	check(!dev_irq_active(dev),"release the GEN1 alarm IRQ");
	if(tm_defaults(9,8,0,0))goto out;
	if(!(dev=new_dev(sensor_path("tm-zone-gen1-nc"),tm_driver,"tm-zone-gen1-nc")))goto out;
	check(tm_driver->probe(dev)==0,
		"configure a GEN1 alarm without a critical trip");
	check(reg_at(TM_REG_SHUTDOWN_CTRL1)==TM_CTRL_RATE_25HZ,
		"keep the default GEN1 threshold bank");
	drop_dev(dev,tm_driver,true),dev=NULL;
	r=0;
out:
	if(dev)drop_dev(dev,tm_driver,false);
	return r;
}

static int test_probe_lite(void){
	qpnp_tm_chip*chip;
	device*dev=NULL;
	int t=0,r=EIO;
	if(tm_defaults(9,0xc0,0,0))goto out;
	if(!(dev=new_dev(sensor_path("tm-zone-lite"),tm_driver,"tm-zone-lite")))goto out;
	check(tm_driver->probe(dev)==0,
		"configure a lite alarm from DT trips");
	chip=dev->data;
	check(chip->thresholds[0]==125000&&chip->thresholds[2]==160000&&
		reg_at(TM_REG_LITE_CFG1)==0x04&&reg_at(TM_REG_LITE_CFG2)==0x08,
		"apply the lite warning and shutdown trips");
	check(reg_at(TM_REG_ALARM_CTRL)==TM_ALARM_FORCE_ENABLE,
		"force enable the lite alarm");
	if(fill8(TM_REG_IRQ_STATUS,1))goto out;
	check(qpnp_tm_ops.get_temp(&chip->thermal,0,&t)==0&&t==127000,
		"read the lite stage through the sensor");
	if(fill8(TM_REG_IRQ_STATUS,0))goto out;
	clear_events();
	check(drop_dev(dev,tm_driver,true)==0&&
		writes_at(TM_REG_ALARM_CTRL)==0,
		"leave the lite alarm enabled on remove");
	dev=NULL;
	r=0;
out:
	if(dev)drop_dev(dev,tm_driver,false);
	return r;
}

static int test_irq(void){
	qpnp_tm_chip*chip;
	device*dev=NULL;
	int r=EIO;
	if(tm_defaults(9,8,0,0))goto out;
	if(!(dev=new_dev(sensor_path("tm-irq"),tm_driver,"tm-irq")))goto out;
	check(tm_driver->probe(dev)==0,"probe an alarm for the IRQ path");
	chip=dev->data;
	check(dev_irq_active(dev),"register the alarm IRQ");
	if(fill8(TM_REG_STATUS,1))goto out;
	check(irq_dispatch_domain(root,0x56,0)&&chip->stage==1&&
		chip->temperature==107000,"update the stage from the alarm IRQ");
	check(irq_dispatch_domain(root,0x56,0)&&chip->temperature==107000,
		"keep the temperature for a repeated alarm IRQ");
	if(fill8(TM_REG_STATUS,0))goto out;
	check(irq_dispatch_domain(root,0x56,0)&&chip->temperature==103000,
		"lower the temperature when the IRQ sees stage 0");
	check(drop_dev(dev,tm_driver,true)==0&&!dev_irq_active(dev),
		"release the alarm IRQ on remove");
	dev=NULL;
	r=0;
out:
	if(dev)drop_dev(dev,tm_driver,false);
	return r;
}

static int test_adc(void){
	qpnp_tm_chip*chip;
	device*dev=NULL;
	int t=0,r=EIO;
	if(adc_provider_start())goto out;
	adc_sim.temperature=42500;
	if(tm_defaults(9,8,0,0))goto out;
	if(!(dev=new_dev(sensor_path("tm-adc"),tm_driver,"tm-adc")))goto out;
	check(tm_driver->probe(dev)==0,"probe an alarm with an ADC channel");
	chip=dev->data;
	check(chip->adc!=NULL,"attach the declared ADC");
	check(qpnp_tm_ops.get_temp(&chip->thermal,0,&t)==0&&t==42500&&
		chip->temperature==42500&&adc_sim.channel==1,
		"read the temperature from the ADC channel");
	check(trip_write(chip,0,200000)==0&&
		reg_at(TM_REG_SHUTDOWN_CTRL1)==
		(TM_CTRL_RATE_25HZ|TM_CTRL_OVERRIDE_STAGE2|3),
		"override stage 2 shutdown above the limit with an ADC");
	adc_sim.temperature=41000;
	if(fill8(TM_REG_STATUS,1))goto out;
	check(irq_dispatch_domain(root,0x50,0)&&chip->temperature==42500&&
		chip->stage==0,"leave the temperature to the ADC on an alarm IRQ");
	check(qpnp_tm_ops.get_temp(&chip->thermal,0,&t)==0&&t==41000,
		"read the next ADC sample");
	adc_sim.error=EIO;
	check(qpnp_tm_ops.get_temp(&chip->thermal,0,&t)==EIO,
		"propagate an ADC read failure");
	adc_sim.error=0;
	check(drop_dev(dev,tm_driver,true)==0,
		"remove the ADC-backed alarm");
	dev=NULL;
	if(tm_defaults(9,8,0,0))goto out;
	if(!(dev=new_dev(sensor_path("tm-adc-defer"),tm_driver,"tm-adc-defer")))goto out;
	check(tm_driver->probe(dev)==EPROBE_DEFER,
		"defer during probe for a missing ADC provider");
	drop_dev(dev,tm_driver,false),dev=NULL;
	if(tm_defaults(9,8,0,0))goto out;
	if(!(dev=new_dev(sensor_path("tm-adc-noname"),tm_driver,"tm-adc-noname")))goto out;
	check(tm_driver->probe(dev)==ENOENT,
		"reject an ADC without a channel name");
	drop_dev(dev,tm_driver,false),dev=NULL;
	adc_sim.temperature=39000;
	adc_sim.channel=0xff;
	if(tm_defaults(9,8,0,0))goto out;
	if(!(dev=new_dev(sensor_path("tm-vadc"),tm_driver,"tm-vadc")))goto out;
	check(tm_driver->probe(dev)==0,
		"probe an alarm with a downstream ADC phandle");
	chip=dev->data;
	check(qpnp_tm_ops.get_temp(&chip->thermal,0,&t)==0&&t==39000&&
		adc_sim.channel==1,"read the downstream ADC channel number");
	drop_dev(dev,tm_driver,true),dev=NULL;
	if(tm_defaults(9,8,0,0))goto out;
	if(!(dev=new_dev(sensor_path("tm-vadc-nochan"),tm_driver,"tm-vadc-nochan")))goto out;
	check(tm_driver->probe(dev)==EINVAL,
		"reject a downstream ADC phandle without a channel");
	drop_dev(dev,tm_driver,false),dev=NULL;
	if(tm_defaults(9,8,0,0))goto out;
	if(!(dev=new_dev(sensor_path("tm-vadc-defer"),tm_driver,"tm-vadc-defer")))goto out;
	check(tm_driver->probe(dev)==EPROBE_DEFER,
		"defer during probe for a missing downstream ADC");
	drop_dev(dev,tm_driver,false),dev=NULL;
	r=0;
out:
	if(dev)drop_dev(dev,tm_driver,false);
	adc_provider_stop();
	return r;
}

static int core_probe_with_fault(const char*id,unsigned offset,int expected,
	unsigned expected_reads,bool absent){
	driver probe_driver={
		.id="temp-alarm-core-test",
		.name="temperature alarm core behavior test",
		.type=DRIVER_GENERIC,
		.data_size=sizeof(qpnp_tm_chip),
	};
	temp_log_capture log={.id=id};
	log_backend*backend=NULL;
	device*dev=NULL;
	of_match*match=NULL;
	int node,r=EIO,result;
	memzero(fixture->faults,sizeof(fixture->faults));
	qcom_pmic_fixture_clear_events(fixture);
	if((node=sensor_path(id))<0||!driver_find_by_node(tree,node,&match)){
		check(false,"find the identity probe test node");
		goto out;
	}
	if(qcom_pmic_fixture_set_fault(fixture,0,reg_addr(offset),EIO,0,0)){
		check(false,"install the identity read fault");
		goto out;
	}
	if(!(dev=device_create_by_driver(&probe_driver))){
		check(false,"allocate the identity probe device");
		goto out;
	}
	probe_driver.probe=tm_driver->probe;
	dev->of=(of_node){.fdt=&tree,.node=node,.match=match};
	snprintf(dev->id,sizeof(dev->id),"%s",id);
	if(device_register(drv_system,dev)){
		check(false,"register the identity probe device");
		goto out;
	}
	backend=log_register_flush_cb_no_replay(
		id,LOG_INFO,capture_temp_log,&log);
	if(!backend){
		check(false,"capture identity probe log output");
		goto out;
	}
	result=driver_call_probe(dev);
	(void)log_unregister_flush_cb(backend);
	backend=NULL;
	check(result==expected,"return the expected identity probe result");
	check(fixture->event_count==expected_reads,
		"perform identity reads only as far as the faulted register");
	if(absent){
		check(dev->absent&&dev->status==DEVICE_FAILED,
			"record a NACKed identity peripheral as absent");
		check(((qpnp_tm_chip *)dev->data)->absent_reports==1&&
			!log.warnings&&!log.errors,
			"report an absent identity peripheral exactly once without warnings");
	}else{
		check(!dev->absent&&dev->status==DEVICE_FAILED,
			"keep a post-identity I/O failure as a real error");
		check(!((qpnp_tm_chip *)dev->data)->absent_reports&&log.warnings,
			"report a post-identity I/O failure");
	}
	check(device_unregister(dev)==0,"unregister the identity probe fixture");
	free(dev->data);
	free(dev);
	dev=NULL;
	r=0;
out:
	if(backend)log_unregister_flush_cb(backend);
	if(dev){
		(void)device_unregister(dev);
		free(dev->data);
		free(dev);
	}
	memzero(fixture->faults,sizeof(fixture->faults));
	return r;
}

static int test_faults(void){
	qpnp_tm_chip chip;
	device dev;
	int r=EIO;
	if(core_probe_with_fault(
		"tm-absent-type",TM_REG_TYPE,ENODEV,1,true
	))goto out;
	if(core_probe_with_fault(
		"tm-absent-subtype",TM_REG_SUBTYPE,ENODEV,2,true
	))goto out;
	if(core_probe_with_fault(
		"tm-error-major",TM_REG_DIG_MAJOR,EIO,3,false
	))goto out;
	if(fill_id(9,8,0,0)||fill8(TM_REG_STATUS,0)||
		fill8(TM_REG_SHUTDOWN_CTRL1,0)||chip_setup(&chip,&dev,"tm-gen1"))goto out;
	if(qcom_pmic_fixture_set_fault(
		fixture,0,reg_addr(TM_REG_SHUTDOWN_CTRL1),EIO,0,0
	))goto out;
	check(qpnp_tm_threshold_init(&chip)==EIO,
		"propagate a threshold bank read failure");
	if(qcom_pmic_fixture_set_fault(fixture,0,reg_addr(TM_REG_TYPE),EIO,0,0))goto out;
	check(qpnp_tm_identify(&chip)==ENODEV,
		"classify a failed identity read as absent hardware");
	r=0;
out:
	return r;
}

static int qcom_pmic_temp_test(void){
	int controller,r=EIO;
	if(build_tree())goto out;
	if(!(tm_driver=driver_find_by_id("qcom-spmi-temp-alarm")))goto out;
	if((controller=fdt_path_offset(tree,"/spmi@0"))<0)goto out;
	if(!(fixture=zalloc(sizeof(*fixture))))goto out;
	if(qcom_pmic_fixture_init(fixture,tree,controller,"pmic-temp-fixture"))goto out;
	if(qcom_pmic_fixture_register(fixture))goto out;
	if(!(root=irq_domain_create(
		"temp-test-intc",tree,fdt_path_offset(tree,"/intc"),
		128,&temp_test_chip,NULL,NULL,NULL,0
	)))goto out;
	if((r=test_kinds()))goto out;
	if((r=test_trip_clamp()))goto out;
	if((r=test_trip_sequences()))goto out;
	if((r=test_probe_v2()))goto out;
	if((r=test_probe_failures()))goto out;
	if((r=test_probe_gen1()))goto out;
	if((r=test_probe_lite()))goto out;
	if((r=test_irq()))goto out;
	if((r=test_adc()))goto out;
	if((r=test_faults()))goto out;
	r=failed?EIO:0;
out:
	if(fixture&&fixture->registered)qcom_pmic_fixture_unregister(fixture);
	free(fixture),fixture=NULL;
	if(root)irq_domain_remove(root),root=NULL;
	/* The thermal core caches parsed trees by address; drop it before reuse. */
	thermal_tree_release(tree);
	free(tree),tree=NULL;
	if(failed)r=EIO;
	log_debug(
		"Qualcomm PMIC temperature alarm: %u passed, %u failed",
		passed,failed
	);
	return r;
}

REGISTER_DRIVER_SELFTEST(
	qcom_pmic_temp,"qcom-pmic-temp",
	"Qualcomm PMIC temperature alarm stages and trips",
	qcom_pmic_temp_test,SELFTEST_DEFAULT
);
