/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "bcl-lmh-test"
#include"../../drivers/thermal/core/thermal-core.h"
#include<kernel/core/of.h>
#include"../../drivers/soc/cpu/cpufreq/cpufreq-domain.h"
#include"../../drivers/soc/cpu/qcom-cpufreq-hw/qcom-cpufreq-hw.h"
#include<kernel/soc/spmi.h>
#include<kernel/power/power_supply.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task-api.h>

typedef struct limits_fixture{
	fdt tree;
	uint64_t dt[512];
	device bus,dev,consumer,freqdev;
	spmi_controller spmi;
	power_supply battery;
	of_node fg_of;
	uint8_t regs[0x4400];
	uint32_t mmio[0x1000/4];
	cpu processor;
	qcom_cpufreq_hw owner;
	qcom_cpufreq_domain hw;
	irq_domain*irq_domain;
	unsigned index,fault;
}limits_fixture;

static int bcl_gen4_test(void);
static const char bcl_gen4_compatible[]="qcom,pm8550-bcl-v5";
static const driver bcl_gen4_fixture_driver={
	.id="bcl-gen4-fixture",
	.name="BCL gen4 selftest fixture",
	.type=DRIVER_GENERIC,
};

static int bcl_test_irq_type(irq_data*data,irq_type type){
	(void)data;(void)type;
	return 0;
}

static irq_chip bcl_test_irq_chip={.name="bcl-test-intc",.set_type=bcl_test_irq_type};

static int bcl_test_irq_translate(
	irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type
){
	(void)domain;
	if(spec->param_count!=2)return EINVAL;
	*hwirq=spec->param[0];
	*type=(irq_type)spec->param[1];
	return 0;
}

static const irq_domain_ops bcl_test_irq_ops={.translate=bcl_test_irq_translate};

static int limits_battery_get(
	power_supply*psy,enum power_supply_property property,
	union power_supply_propval*value
){
	(void)psy;
	if(property!=POWER_SUPPLY_PROP_CAPACITY)return EINVAL;
	value->intval=63;
	return 0;
}

static int limits_read(spmi_controller*c,uint8_t op,uint8_t sid,uint16_t addr,uint8_t*buf,size_t len){
	limits_fixture*f=c->private;
	(void)op;(void)sid;
	if(addr==f->fault)return EIO;
	if(addr+len>sizeof(f->regs))return ERANGE;
	memcpy(buf,f->regs+addr,len);
	return 0;
}

static int limits_write(spmi_controller*c,uint8_t op,uint8_t sid,uint16_t addr,const uint8_t*buf,size_t len){
	limits_fixture*f=c->private;
	(void)op;(void)sid;
	if(addr==f->fault)return EIO;
	if(addr+len>sizeof(f->regs))return ERANGE;
	memcpy(f->regs+addr,buf,len);
	return 0;
}

static int limits_index_get(cpufreq_domain*domain,unsigned*index){
	limits_fixture*f=cpufreq_domain_driver_data(domain);
	*index=f->index;
	return 0;
}

static int limits_index_set(cpufreq_domain*domain,unsigned index){
	limits_fixture*f=cpufreq_domain_driver_data(domain);
	f->index=index;
	return 0;
}

static int limits_test(void){
	static const spmi_controller_ops spmi_ops={.read=limits_read,.write=limits_write};
	static const cpufreq_domain_ops freq_ops={.get_driver_index=limits_index_get,.set_driver_index=limits_index_set};
	static const cpufreq_opp opps[]={
		{.frequency_hz=300000000,.driver_index=0},
		{.frequency_hz=600000000,.driver_index=1},
		{.frequency_hz=1200000000,.driver_index=2},
	};
	limits_fixture*f=zalloc(sizeof(*f));
	const driver*drv=driver_find_by_id("qcom-spmi-bcl");
	cpufreq_domain*domain=NULL;
	thermal_sensor*sensor=NULL;
	struct sensor_channel*ch0=NULL,*ch1=NULL,*ch2=NULL,*ch3=NULL,*ch5=NULL;
	struct sensor_device*provider=NULL;
	unsigned passed=0,failed=0;
	int r=EINVAL,value,node;
	bool probed=false,recovered=false;
	power_supply*battery=NULL;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if(!f)return ENOMEM;
	memzero(f,sizeof(*f));
	f->tree=f->dt;
	if(!drv||fdt_create_empty_tree(f->tree,sizeof(f->dt)))goto out;
	if(fdt_add_subnode(f->tree,0,"cpu")<0||fdt_add_subnode(f->tree,0,"consumer")<0||
		fdt_add_subnode(f->tree,0,"spmi")<0||fdt_add_subnode(f->tree,0,"fg")<0)goto out;
	node=fdt_add_subnode(f->tree,0,"intc");
	if(node<0||fdt_setprop(f->tree,node,"interrupt-controller",NULL,0)||
		fdt_setprop_u32(f->tree,node,"#interrupt-cells",2)||
		fdt_setprop_u32(f->tree,node,"phandle",9))goto out;
	node=of_path_offset(f->tree,"/fg");
	if(fdt_setprop_string(f->tree,node,"compatible","qcom,fg-gen3"))goto out;
	f->fg_of=(of_node){.fdt=&f->tree,.node=node};
	node=of_path_offset(f->tree,"/spmi");
	if(fdt_add_subnode(f->tree,node,"pmic")<0)goto out;
	node=of_path_offset(f->tree,"/spmi/pmic");
	if(fdt_setprop_u32(f->tree,node,"reg",2)||fdt_add_subnode(f->tree,node,"bcl")<0)goto out;
	node=of_path_offset(f->tree,"/spmi/pmic/bcl");
	fdt32_t reg[]={cpu_to_fdt32(0x4200),cpu_to_fdt32(255),cpu_to_fdt32(0x4300),cpu_to_fdt32(255)};
	static const char interrupt_names[]=
		"bcl-high-ibat\0bcl-very-high-ibat\0bcl-low-vbat\0"
		"bcl-very-low-vbat\0bcl-crit-low-vbat\0";
	if(fdt_setprop(f->tree,node,"reg",reg,sizeof(reg))||fdt_setprop_u32(f->tree,node,"phandle",1)||
		fdt_setprop_u32(f->tree,node,"#thermal-sensor-cells",1)||
		fdt_setprop_u32(f->tree,node,"interrupt-parent",9)||
		fdt_setprop(f->tree,node,"interrupt-names",interrupt_names,
			sizeof(interrupt_names))||
		fdt_setprop_string(f->tree,node,"compatible","qcom,msm-bcl-lmh"))goto out;
	{
		fdt32_t interrupts[10];
		for(unsigned i=0;i<5;i++){
			interrupts[i*2]=cpu_to_fdt32(i);
			interrupts[i*2+1]=cpu_to_fdt32(IRQ_TYPE_EDGE_RISING);
		}
		if(fdt_setprop(f->tree,node,"interrupts",interrupts,sizeof(interrupts)))goto out;
	}
	node=of_path_offset(f->tree,"/consumer");
	fdt32_t sensors[]={cpu_to_fdt32(1),cpu_to_fdt32(2)};
	if(fdt_setprop(f->tree,node,"thermal-sensors",sensors,sizeof(sensors)))goto out;
	node=of_path_offset(f->tree,"/cpu");
	if(fdt_setprop_u32(f->tree,node,"#cooling-cells",2))goto out;
	f->irq_domain=irq_domain_create("bcl-test-intc",f->tree,
		fdt_path_offset(f->tree,"/intc"),8,&bcl_test_irq_chip,
		&bcl_test_irq_ops,NULL,NULL,0);
	if(!f->irq_domain)goto out;
	f->processor.of=(of_node){.fdt=&f->tree,.node=of_path_offset(f->tree,"/cpu")};
	f->processor.index=63;
	f->consumer.of=(of_node){.fdt=&f->tree,.node=of_path_offset(f->tree,"/consumer")};
	f->dev.of=(of_node){.fdt=&f->tree,.node=of_path_offset(f->tree,"/spmi/pmic/bcl")};
	(void)driver_find_by_node(f->tree,f->dev.of.node,&f->dev.of.match);
	strcpy(f->dev.id,"bcl-test");
	f->dev.data=zalloc(drv->data_size);
	if(!f->dev.data){r=ENOMEM;goto out;}
	f->spmi=(spmi_controller){.dev=&f->bus,.node={.fdt=&f->tree,.node=of_path_offset(f->tree,"/spmi")},.ops=&spmi_ops,.private=f};
	strcpy(f->spmi.name,"limits-test");
	if((r=spmi_controller_register(&f->spmi))!=0)goto out;
	f->regs[0x425c]=f->regs[0x425e]=90;
	f->regs[0x425d]=f->regs[0x425f]=20;
	r=drv->probe(&f->dev);
	check(!r);
	if(r)goto out;
	probed=true;
	check(f->regs[0x4246]==128&&f->regs[0x4315]==7);
	sensor=thermal_sensor_get_index(&f->consumer,0);
	check(sensor!=NULL);
	if(!sensor)goto out;
	provider=sensor_channel_device(sensor->native);
	check(provider!=NULL);
	if(!provider)goto out;
	check(provider->channels[0].type==SENSOR_TYPE_CURRENT);
	check(provider->channels[2].type==SENSOR_TYPE_VOLTAGE);
	check(provider->channels[5].type!=SENSOR_TYPE_TEMPERATURE);
	check(provider->class==SENSOR_CLASS_POWER);
	ch0=sensor_channel_get_device(provider,0);
	ch1=sensor_channel_get_device(provider,1);
	ch2=sensor_channel_get_device(provider,2);
	ch3=sensor_channel_get_device(provider,3);
	ch5=sensor_channel_get_device(provider,5);
	int64_t sample=0,raw=0;
	check(ch0&&ch1&&ch2&&ch3&&ch5);
	check(ch5&&!sensor_channel_read_sample(ch5,&raw,&sample)&&raw==100&&sample==100000);
	static const enum power_supply_property battery_properties[]={
		POWER_SUPPLY_PROP_CAPACITY,
	};
	static const power_supply_desc battery_desc={
		.name="battery-test",.type=POWER_SUPPLY_TYPE_BATTERY,
		.properties=battery_properties,.num_properties=1,
		.get_property=limits_battery_get,
	};
	power_supply_config battery_config={.of_node=&f->fg_of};
	battery=power_supply_register(NULL,&battery_desc,&battery_config);
	check(battery!=NULL);
	if(!battery)goto out;
	check(ch5&&!sensor_channel_read_sample(ch5,&raw,&sample)&&raw==63&&sample==63000);
	check(!thermal_sensor_get_temp(sensor,&value)&&value==3510&&f->regs[0x4248]==4);
	check(ch0&&!sensor_channel_read(ch0,&sample)&&sample==1600000);
	check(ch2&&!sensor_channel_read(ch2,&sample)&&sample==3510000);
	thermal_trip startup_trip={.temperature=3200,.hysteresis=100,.type=THERMAL_TRIP_ACTIVE};
	thermal_zone startup_zone={.native_sensor=sensor->native,.tracks_low=true,
		.trips=&startup_trip,.trip_count=1,.polling_delay_ms=0,.passive_delay_ms=0};
	mutex_init(&startup_zone.trip_lock,"bcl-startup-thermal-zone");
	f->regs[0x425c]=f->regs[0x425e]=80;
	check(thermal_update_zone(&startup_zone)==THERMAL_POLL_DEFAULT_MS&&startup_trip.tripped);
	f->regs[0x425c]=f->regs[0x425e]=86;
	check(thermal_update_zone(&startup_zone)==0&&!startup_trip.tripped);
	f->regs[0x425c]=f->regs[0x425e]=90;
	check(ch0&&sensor_channel_set_thresholds(ch0,INT64_MIN,INT64_C(4000000),0)==0&&
		f->regs[0x4278]==50);
	check(ch2&&sensor_channel_set_thresholds(ch2,INT64_C(3200000),INT64_MAX,0)==0&&
		f->regs[0x4272]==82);
	check(ch3&&sensor_channel_set_thresholds(ch3,INT64_C(2800000),INT64_MAX,0)==0&&
		f->regs[0x4275]==3);
	check(ch2&&sensor_channel_set_thresholds(ch2,INT64_C(3200000),INT64_C(3300000),0)==EOPNOTSUPP&&
		f->regs[0x4272]==82);
	check(ch0&&sensor_channel_set_thresholds(ch0,INT64_C(3900000),INT64_C(4000000),0)==
		EOPNOTSUPP&&f->regs[0x4278]==50);
	check(ch0&&sensor_channel_set_thresholds(ch0,INT64_MIN,INT64_C(20000000),0)==ERANGE);
	f->fault=0x4279;
	check(ch1&&sensor_channel_set_thresholds(ch1,INT64_MIN,INT64_C(4800000),0)==EIO);
	f->fault=0;
	cpu*processors[]={&f->processor};
	cpufreq_domain_config config={.name="limits-test",.dev=&f->freqdev,.cpus=processors,.cpu_count=1,
		.opps=opps,.opp_count=ARRAY_SIZE(opps),.ops=&freq_ops,.driver_data=f};
	domain=cpufreq_domain_register(&config);
	check(domain&&domain->cooling[0].cooling.registered);
	if(!domain)goto out;
	check(!cpufreq_set_governor(domain,"performance"));
	check(!cpufreq_domain_set_rate(domain,1200000000)&&f->index==2);
	thermal_cooling_device*cooling=&domain->cooling[0].cooling;
	thermal_trip trip={.temperature=3200,.hysteresis=100,.type=THERMAL_TRIP_ACTIVE};
	thermal_map map={.cooling=cooling,.resolved_upper=2,.resolved_lower=2};
	thermal_zone zone={.native_sensor=sensor->native,.tracks_low=true,
		.trips=&trip,.trip_count=1,.polling_delay_ms=0,.passive_delay_ms=0,
		.maps=&map,.map_count=1};
	mutex_init(&zone.trip_lock,"bcl-thermal-zone-trips");
	f->regs[0x425c]=f->regs[0x425e]=80;
	check(thermal_update_zone(&zone)==THERMAL_POLL_DEFAULT_MS&&trip.tripped&&
		cooling->governor_target==2);
	check(!thermal_cooling_set_cur_state(cooling,cooling->governor_target)&&f->index==0);
	f->regs[0x425c]=f->regs[0x425e]=84;
	check(thermal_update_zone(&zone)==THERMAL_POLL_DEFAULT_MS&&trip.tripped);
	f->regs[0x425c]=f->regs[0x425e]=86;
	check(thermal_update_zone(&zone)==0&&!trip.tripped);
	f->owner.soc=&qcom_cpufreq_v1;
	f->owner.xo_rate=19200000;
	f->hw=(qcom_cpufreq_domain){.owner=&f->owner,.base=(uint8_t*)f->mmio,.frequency_domain=domain};
	f->mmio[0x704/4]=32;
	check(!qcom_cpufreq_lmh_poll_once(&f->hw,&recovered)&&!recovered&&f->index==0);
	check(!thermal_cooling_set_cur_state(cooling,0)&&f->index==1);
	check(!cpufreq_domain_set_rate(domain,1200000000)&&f->index==1);
	f->mmio[0x704/4]=0;
	check(!qcom_cpufreq_lmh_poll_once(&f->hw,&recovered)&&!recovered&&f->index==0);
	f->mmio[0x704/4]=63;
	check(!qcom_cpufreq_lmh_poll_once(&f->hw,&recovered)&&recovered&&f->index==2);
	check(!thermal_cooling_set_cur_state(cooling,1)&&f->index==1);
	check(!qcom_cpufreq_lmh_poll_once(&f->hw,&recovered)&&recovered&&f->index==1);
	for(unsigned variant=0;variant<3;variant++){
		f->owner.soc=variant==0?&qcom_cpufreq_osm_v2:variant==1?&qcom_cpufreq_v1:&qcom_cpufreq_epss;
		const qcom_cpufreq_soc_data*soc=f->owner.soc;
		f->owner.alternate_rate=300000000;
		f->hw=(qcom_cpufreq_domain){.owner=&f->owner,.base=(uint8_t*)f->mmio,.enabled=true,.irq_registered=true};
		memzero(f->mmio,sizeof(f->mmio));
		for(unsigned i=0;i<QCOM_CPUFREQ_LUT_MAX_ENTRIES;i++){
			unsigned lval=i?i==1?46:92:0;
			f->mmio[(soc->reg_freq_lut+i*soc->lut_row_size)/4]=(lval?BIT(30):0)|4U<<16|lval;
			f->mmio[(soc->reg_volt_lut+i*soc->lut_row_size)/4]=800;
		}
		check(!qcom_cpufreq_read_lut(&f->hw)&&f->hw.lut_count==3&&f->hw.selectable_count==3);
		cpufreq_domain raw={.driver_data=&f->hw};
		uint64_t rate=0;
		uint32_t vote=soc->reg_current_vote?:soc->reg_domain_state;
		f->mmio[vote/4]=0xfffffc9cU;
		check(!qcom_cpufreq_domain_ops.read_rate(&raw,&rate)&&rate==300000000);
		f->mmio[soc->reg_perf_state/4]=1;
		check(!qcom_cpufreq_domain_ops.read_rate(&raw,&rate)&&rate==883200000);
		f->mmio[soc->reg_perf_state/4]=2;
		check(!qcom_cpufreq_domain_ops.read_rate(&raw,&rate)&&rate==1766400000);
		f->mmio[soc->reg_perf_state/4]=UINT_MAX;
		unsigned index=0;
		check(!qcom_cpufreq_domain_ops.get_driver_index(&raw,&index)&&index==QCOM_CPUFREQ_LUT_MAX_ENTRIES-1U);
		check(!qcom_cpufreq_domain_ops.read_rate(&raw,&rate)&&rate==1766400000);
		f->mmio[soc->reg_perf_state/4]=2;
		f->mmio[vote/4]=64;
		check(!qcom_cpufreq_domain_ops.read_rate(&raw,&rate)&&rate==1228800000);
		f->mmio[soc->reg_perf_state/4]=0;
		check(!qcom_cpufreq_domain_ops.read_rate(&raw,&rate)&&rate==300000000);
		f->hw.irq_registered=false;
		check(qcom_cpufreq_domain_ops.read_rate(&raw,&rate)==(soc->downstream?0:ENOTSUP));
	}
	r=0;
out:
	if(battery)check(!power_supply_unregister(battery));
	if(domain)check(!cpufreq_domain_unregister(domain));
	if(ch0)sensor_channel_put(ch0);
	if(ch1)sensor_channel_put(ch1);
	if(ch2)sensor_channel_put(ch2);
	if(ch3)sensor_channel_put(ch3);
	if(ch5)sensor_channel_put(ch5);
	if(sensor)thermal_sensor_put(sensor);
	if(probed)check(!drv->remove(&f->dev));
	thermal_tree_release(f->tree);
	if(f->spmi.registered)check(!spmi_controller_unregister(&f->spmi));
	if(f->irq_domain){
		(void)irq_domain_dispose_mappings(f->irq_domain);
		(void)irq_domain_remove(f->irq_domain);
	}
	free(f->dev.data);f->dev.data=NULL;
	free(f);
	if(!r&&bcl_gen4_test())failed++;
	log_info("BCL/LMH self test done: %u passed, %u failed",passed,failed);
	return r?:failed?EIO:0;
}

static thermal_zone*bcl_find_low_zone(fdt tree,const char*name){
	for(unsigned attempt=0;attempt<100;attempt++){
		thermal_zone*found=NULL;
		mutex_lock_uninterruptible(&thermal_registry_lock);
		for(thermal_zone*zone=thermal_zones;zone;zone=zone->next){
			if(zone->tree!=tree||strcmp(zone->name,name))continue;
			if(zone->native_sensor&&zone->tracks_low)found=zone;
			break;
		}
		mutex_unlock(&thermal_registry_lock);
		if(found)return found;
		task_msleep(10);
	}
	return NULL;
}

static int bcl_gen4_test(void){
	limits_fixture*fp=zalloc(sizeof(*fp));
#define f (*fp)
	static const spmi_controller_ops spmi_ops={.read=limits_read,.write=limits_write};
	const driver*drv=driver_find_by_id("qcom-spmi-bcl");
	thermal_sensor*sensor=NULL;
	struct sensor_device*provider=NULL;
	struct sensor_channel*ch2=NULL,*ch5=NULL;
	thermal_zone*zone=NULL;
	spmi_device probe_spmi;
	unsigned passed=0,failed=0;
	uint8_t revision=0,param=0;
	uint32_t base=0;
	int r=EINVAL,node,consumer,zones,zone_node,trips,trip;
	bool probed=false,dev_registered=false;
	if(!fp)return ENOMEM;
	memzero(&f,sizeof(f));
	f.tree=f.dt;
	if(!drv||fdt_create_empty_tree(f.tree,sizeof(f.dt)))goto out;
	if(fdt_add_subnode(f.tree,0,"spmi")<0||
		fdt_add_subnode(f.tree,0,"consumer")<0)goto out;
	node=fdt_path_offset(f.tree,"/spmi");
	if(node<0||fdt_add_subnode(f.tree,node,"pmic")<0)goto out;
	node=fdt_path_offset(f.tree,"/spmi/pmic");
	if(node<0||fdt_setprop_u32(f.tree,node,"reg",2)||
		fdt_add_subnode(f.tree,node,"bcl")<0)goto out;
	node=fdt_path_offset(f.tree,"/spmi/pmic/bcl");
	fdt32_t reg[]={cpu_to_fdt32(0x4200),cpu_to_fdt32(255),
		cpu_to_fdt32(0x4300),cpu_to_fdt32(255)};
	if(node<0||fdt_setprop(f.tree,node,"reg",reg,sizeof(reg))||
		fdt_setprop_u32(f.tree,node,"phandle",1)||
		fdt_setprop_u32(f.tree,node,"#thermal-sensor-cells",1)||
		fdt_setprop_string(f.tree,node,"compatible","qcom,pm8550-bcl-v5"))goto out;
	fdt32_t sensor_args[]={cpu_to_fdt32(1),cpu_to_fdt32(2)};
	consumer=fdt_path_offset(f.tree,"/consumer");
	if(consumer<0||fdt_setprop(f.tree,consumer,"thermal-sensors",
		sensor_args,sizeof(sensor_args)))goto out;
	zones=fdt_add_subnode(f.tree,0,"thermal-zones");
	if(zones<0||(zone_node=fdt_add_subnode(f.tree,zones,"bcl-gen4-vbat"))<0||
		fdt_setprop(f.tree,zone_node,"thermal-sensors",sensor_args,sizeof(sensor_args))||
		fdt_setprop_u32(f.tree,zone_node,"polling-delay",75)||
		fdt_setprop_u32(f.tree,zone_node,"polling-delay-passive",20)||
		(trips=fdt_add_subnode(f.tree,zone_node,"trips"))<0||
		(trip=fdt_add_subnode(f.tree,trips,"low-vbat"))<0||
		fdt_setprop_u32(f.tree,trip,"temperature",3600)||
		fdt_setprop_u32(f.tree,trip,"hysteresis",100)||
		fdt_setprop_string(f.tree,trip,"type","passive"))goto out;
	node=fdt_path_offset(f.tree,"/spmi/pmic/bcl");
	consumer=fdt_path_offset(f.tree,"/consumer");
	if(node<0||consumer<0)goto out;
	node=fdt_path_offset(f.tree,"/spmi/pmic/bcl");
	f.dev.of=(of_node){.fdt=&f.tree,.node=node};
	f.dev.driver=&bcl_gen4_fixture_driver;
	f.dev.of.match=NULL;
	for(of_match*match=drv->of;match&&match->compatible;match++)
		if(!strcmp(match->compatible,bcl_gen4_compatible)){
			f.dev.of.match=match;
			break;
		}
	if(!f.dev.of.match){
		log_error("BCL gen4 fixture has no qcom-spmi-bcl OF match");
		goto out;
	}
	strcpy(f.dev.id,"bcl-gen4-test");
	f.dev.data=zalloc(drv->data_size);
	if(!f.dev.data)goto out;
	f.spmi=(spmi_controller){.dev=&f.bus,
		.node={.fdt=&f.tree,.node=fdt_path_offset(f.tree,"/spmi")},
		.ops=&spmi_ops,.private=&f};
	strcpy(f.spmi.name,"bcl-gen4-test");
	if((r=spmi_controller_register(&f.spmi))!=0)goto out;
	if((r=device_register(drv_system,&f.dev))!=0)goto out;
	dev_registered=true;
	f.regs[0x4201]=5;
	f.regs[0x420e]=BIT(0);
	f.regs[0x4272]=0xa5;
	f.regs[0x4276]=19030&0xff;
	f.regs[0x4277]=19030>>8;
	if((r=of_read_u32_index(&f.dev.of,"reg",0,&base))!=0||base!=0x4200){
		log_error("BCL gen4 fixture base read failed: %d, base 0x%x",r,base);
		goto out;
	}
	if((r=spmi_device_init(&f.dev,&probe_spmi))!=0){
		log_error("BCL gen4 fixture SPMI setup failed: %d",r);
		goto out;
	}
	if((r=spmi_read(&probe_spmi,(uint16_t)(base+0x01),&revision,1))!=0||revision!=5||
		(r=spmi_read(&probe_spmi,(uint16_t)(base+0x0e),&param,1))!=0||param!=BIT(0)){
		log_error("BCL gen4 fixture SPMI read failed: %d, rev %u, param 0x%x",r,revision,param);
		goto out;
	}
	f.consumer.of=(of_node){.fdt=&f.tree,.node=consumer};
	r=drv->probe(&f.dev);
	if(r)log_error("BCL gen4 probe failed: %d",r);
	check(!r);
	if(r)goto out;
	probed=true;
	sensor=thermal_sensor_get_index(&f.consumer,0);
	check(sensor!=NULL);
	if(!sensor)goto out;
	provider=sensor_channel_device(sensor->native);
	ch2=sensor_channel_get_device(provider,2);
	ch5=sensor_channel_get_device(provider,5);
	check(ch2&&ch5);
	if(!ch2||!ch5)goto out;
	check(sensor_channel_set_thresholds(ch2,INT64_C(3600000),INT64_MAX,0)==
		EOPNOTSUPP&&f.regs[0x4272]==0xa5);
	check(sensor_channel_set_thresholds(ch5,INT64_MIN,INT64_MAX,0)!=0&&
		f.regs[0x4272]==0xa5);
	zone=bcl_find_low_zone(f.tree,"bcl-gen4-vbat");
	check(zone!=NULL);
	if(!zone)goto out;
	check(zone->polling_delay_ms==75&&zone->passive_delay_ms==20&&zone->tracks_low);
	check(thermal_update_zone(zone)==75&&!zone->trips[0].tripped);
	f.regs[0x4276]=18034&0xff;
	f.regs[0x4277]=18034>>8;
	check(thermal_update_zone(zone)==20&&zone->trips[0].tripped);
	check(f.regs[0x4272]==0xa5);
	f.regs[0x4276]=19030&0xff;
	f.regs[0x4277]=19030>>8;
	check(thermal_update_zone(zone)==75&&!zone->trips[0].tripped);
	r=failed?EIO:0;
out:
	if(ch2)sensor_channel_put(ch2);
	if(ch5)sensor_channel_put(ch5);
	if(sensor)thermal_sensor_put(sensor);
	if(probed&&drv->remove(&f.dev))failed++;
	thermal_tree_release(f.tree);
	if(f.spmi.registered&&spmi_controller_unregister(&f.spmi))failed++;
	if(dev_registered&&device_unregister(&f.dev))failed++;
	free(f.dev.data);f.dev.data=NULL;
	free(fp);
#undef f
	log_info("BCL gen4 thermal self test done: %u passed, %u failed",passed,failed);
	return r?:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(bcl_lmh,"bcl-lmh","Battery limits and CPU cooling",limits_test,SELFTEST_DEFAULT);
