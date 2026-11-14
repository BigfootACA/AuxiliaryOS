/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "smb2-parallel-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/soc/spmi.h>
#include<kernel/sensors/sensor.h>
#include<kernel/power/power_supply.h>
#include<kernel/power/regulator.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/thermal/core/thermal-core.h"

typedef struct smb2_fixture{
	device dev,bus,adcdev,secondary,pdphy;
	spmi_controller spmi;
	struct sensor_device adc;
	irq_chip irqchip;
	irq_domain*domain;
	power_supply*parallel;
	fdt tree;
	uint64_t dt[1024];
	uint8_t regs[0x1800];
	unsigned parallel_ua,parallel_uv,fault;
	unsigned irq_translations[5];
	bool parallel_on,bad_order,fail_parallel,fail_irq;
}smb2_fixture;

static int smb2_test_read(spmi_controller*c,uint8_t op,uint8_t sid,uint16_t addr,uint8_t*buf,size_t len){
	smb2_fixture*f=c->private;
	(void)op;(void)sid;
	if(addr==f->fault)return EIO;
	if(addr+len>sizeof(f->regs))return ERANGE;
	memcpy(buf,f->regs+addr,len);
	return 0;
}

static int smb2_test_write(spmi_controller*c,uint8_t op,uint8_t sid,uint16_t addr,const uint8_t*buf,size_t len){
	smb2_fixture*f=c->private;
	(void)op;(void)sid;
	if(addr==f->fault)return EIO;
	if(addr+len>sizeof(f->regs))return ERANGE;
	if(addr==0x1061&&f->parallel_on)f->bad_order=true;
	memcpy(f->regs+addr,buf,len);
	return 0;
}

static int smb2_test_adc(struct sensor_device*adc,unsigned channel,int64_t*value){
	(void)adc;
	if(channel>1)return EINVAL;
	*value=channel?5000000:1200000;
	return 0;
}

static int smb2_test_parallel_get(power_supply*psy,enum power_supply_property prop,union power_supply_propval*value){
	smb2_fixture*f=power_supply_get_drvdata(psy);
	value->intval=prop==POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX?1500000:
		prop==POWER_SUPPLY_PROP_INPUT_SUSPEND?!f->parallel_on:(int)f->parallel_ua;
	return 0;
}

static int smb2_test_parallel_set(power_supply*psy,enum power_supply_property prop,const union power_supply_propval*value){
	smb2_fixture*f=power_supply_get_drvdata(psy);
	if(prop==POWER_SUPPLY_PROP_INPUT_SUSPEND)f->parallel_on=!value->intval;
	else if(prop==POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE)f->parallel_uv=value->intval;
	else if(prop==POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT){
		if(f->fail_parallel)return EIO;
		f->parallel_ua=value->intval;
	}else return EINVAL;
	return 0;
}

static int smb2_test_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	smb2_fixture*f=domain->host_data;
	if(spec->param_count!=1||spec->param[0]>=ARRAY_SIZE(f->irq_translations))return EINVAL;
	f->irq_translations[spec->param[0]]++;
	*hwirq=spec->param[0];
	*type=IRQ_TYPE_EDGE_RISING;
	return 0;
}

static int smb2_test_irq_type(irq_data*data,irq_type type){
	smb2_fixture*f=data->domain->host_data;
	return f->fail_irq&&!data->hwirq&&type!=IRQ_TYPE_NONE?ENOENT:0;
}

static int smb2_test_tree(smb2_fixture*f,bool primary){
	int node,charger,usb_chgpth;
	f->tree=f->dt;
	if(fdt_create_empty_tree(f->tree,sizeof(f->dt)))return EINVAL;
	const char*names[]={"pmic","adc","intc","parallel","battery","pdphy"};
	for(unsigned i=0;i<ARRAY_SIZE(names);i++)if(fdt_add_subnode(f->tree,0,names[i])<0)return EINVAL;
	node=of_path_offset(f->tree,"/pmic");
	if(fdt_setprop_u32(f->tree,node,"reg",2)||(charger=fdt_add_subnode(f->tree,node,"charger"))<0)return EINVAL;
	node=of_path_offset(f->tree,"/adc");
	if(fdt_setprop_u32(f->tree,node,"phandle",1)||fdt_setprop_u32(f->tree,node,"#io-channel-cells",1))return EINVAL;
	node=of_path_offset(f->tree,"/intc");
	if(fdt_setprop_u32(f->tree,node,"phandle",2)||fdt_setprop_u32(f->tree,node,"#interrupt-cells",1))return EINVAL;
	node=of_path_offset(f->tree,"/parallel");
	if(fdt_setprop_string(f->tree,node,"compatible","qcom,smb1355"))return EINVAL;
	node=of_path_offset(f->tree,"/battery");
	if(fdt_setprop_u32(f->tree,node,"phandle",3)||
		fdt_setprop_u32(f->tree,node,"constant-charge-current-max-microamp",2200000)||
		fdt_setprop_u32(f->tree,node,"constant-charge-voltage-max-microvolt",4200000))return EINVAL;
	charger=of_path_offset(f->tree,"/pmic/charger");
	node=charger;
	fdt32_t adc[]={cpu_to_fdt32(1),0,cpu_to_fdt32(1),cpu_to_fdt32(1)};
	static const char adc_names[]="usbin_i\0usbin_v";
	if(fdt_setprop_string(f->tree,node,"compatible","qcom,qpnp-smb2")||
		fdt_setprop_u32(f->tree,node,"qcom,fcc-max-ua",3100000)||
		fdt_setprop_u32(f->tree,node,"qcom,usb-icl-ua",2750000)||
		fdt_setprop_u32(f->tree,node,"qcom,fv-max-uv",4400000)||
		fdt_setprop_u32(f->tree,node,"monitored-battery",3)||
		fdt_setprop(f->tree,node,"io-channels",adc,sizeof(adc))||
		fdt_setprop(f->tree,node,"io-channel-names",adc_names,sizeof(adc_names)))return EINVAL;
	charger=of_path_offset(f->tree,"/pmic/charger");
	if((node=fdt_add_subnode(f->tree,charger,"chgr@1000"))<0||fdt_setprop_u32(f->tree,node,"reg",0x1000))return EINVAL;
	charger=of_path_offset(f->tree,"/pmic/charger");
	usb_chgpth=fdt_add_subnode(f->tree,charger,"qcom,usb-chgpth@1300");
	fdt32_t irqs[]={0,cpu_to_fdt32(1),cpu_to_fdt32(2),cpu_to_fdt32(3),cpu_to_fdt32(4)};
	static const char irq_names[]="usbin-plugin\0bat-ov\0wdog-bark\0usbin-icl-change";
	static const char both_names[]="usb-plugin\0bat-ov\0wdog-bark\0usbin-icl-change\0usbin-plugin";
	if(usb_chgpth<0||fdt_setprop_u32(f->tree,usb_chgpth,"reg",0x1300)||
		fdt_setprop_u32(f->tree,usb_chgpth,"interrupt-parent",2)||
		fdt_setprop(f->tree,usb_chgpth,"interrupts",irqs,primary?sizeof(irqs):sizeof(irqs)-sizeof(*irqs))||
		fdt_setprop(f->tree,usb_chgpth,"interrupt-names",primary?both_names:irq_names,
			primary?sizeof(both_names):sizeof(irq_names)))return EINVAL;
	charger=of_path_offset(f->tree,"/pmic/charger");
	node=fdt_add_subnode(f->tree,charger,"qcom,smb2-vbus");
	if(node<0||fdt_setprop_u32(f->tree,node,"phandle",4)||
		fdt_setprop_string(f->tree,node,"compatible","qcom,smb2-vbus"))return EINVAL;
	charger=of_path_offset(f->tree,"/pmic/charger");
	node=fdt_add_subnode(f->tree,charger,"qcom,smb2-vconn");
	if(node<0||fdt_setprop_u32(f->tree,node,"phandle",5))return EINVAL;
	node=of_path_offset(f->tree,"/pdphy");
	fdt32_t vbus_supply=cpu_to_fdt32(4);
	if(fdt_setprop_string(f->tree,node,"compatible","qcom,qpnp-pdphy")||
		fdt_setprop(f->tree,node,"vbus-supply",&vbus_supply,sizeof(vbus_supply)))return EINVAL;
	f->pdphy.of=(of_node){.fdt=&f->tree,.node=of_path_offset(f->tree,"/pdphy")};
	f->dev.of=(of_node){.fdt=&f->tree,.node=of_path_offset(f->tree,"/pmic/charger")};
	f->adcdev.of=(of_node){.fdt=&f->tree,.node=of_path_offset(f->tree,"/adc")};
	f->secondary.of=(of_node){.fdt=&f->tree,.node=of_path_offset(f->tree,"/parallel")};
	return 0;
}

static int smb2_test_set(power_supply*psy,enum power_supply_property prop,int value){
	union power_supply_propval val={.intval=value};
	return power_supply_set_property(psy,prop,&val);
}

static int smb2_parallel_case(unsigned mode){
	static const spmi_controller_ops spmi_ops={.read=smb2_test_read,.write=smb2_test_write};
	static const struct sensor_ops adc_ops={.read=smb2_test_adc};
	static const struct sensor_channel_spec adc_channels[]={
		{.type=SENSOR_TYPE_CURRENT,.flags=SENSOR_CH_PROCESSED,.scale={1,1}},
		{.type=SENSOR_TYPE_VOLTAGE,.index=1,.flags=SENSOR_CH_PROCESSED,.scale={1,1}},
	};
	static const irq_domain_ops irq_ops={.translate=smb2_test_translate};
	static const driver adc_driver={.id="smb2-test-adc",.name="Charger test ADC",.type=DRIVER_GENERIC};
	static const enum power_supply_property props[]={POWER_SUPPLY_PROP_INPUT_SUSPEND,
		POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE,
		POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX};
	static const power_supply_desc parallel_desc={.name="smb2-secondary-test",.properties=props,.num_properties=ARRAY_SIZE(props),
		.get_property=smb2_test_parallel_get,.set_property=smb2_test_parallel_set};
	smb2_fixture*f=zalloc(sizeof(*f));
	const driver*drv=NULL;
	power_supply*main=NULL;
	regulator*pdphy_vbus=NULL;
	unsigned passed=0,failed=0;
	int r=ENOMEM;
	uint8_t original_vbus_source=0,original_vconn_source=0;
	bool probed=false,provider=false,charger_registered=false;
	if(!f)return r;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	f->fail_irq=mode==2;
	if((r=smb2_test_tree(f,mode!=0))!=0)goto out;
	drv=driver_find_by_node(f->tree,f->dev.of.node,&f->dev.of.match);
	if(!drv){r=ENODEV;goto out;}
	f->dev.driver=drv;
	f->dev.status=DEVICE_STOPPED;
	spinlock_init(&f->dev.lock);
	spinlock_init(&f->dev.tx_lock);
	f->dev.data=zalloc(drv->data_size);
	if(!f->dev.data){r=ENOMEM;goto out;}
	strcpy(f->dev.id,"smb2-test");
	f->spmi=(spmi_controller){.dev=&f->bus,.node={.fdt=&f->tree,.node=0},.ops=&spmi_ops,.private=f};
	strcpy(f->spmi.name,"smb2-test");
	if((r=spmi_controller_register(&f->spmi))!=0)goto out;
	f->adcdev.driver=&adc_driver;f->adcdev.status=DEVICE_STARTED;
	spinlock_init(&f->adcdev.lock);spinlock_init(&f->adcdev.tx_lock);
	strcpy(f->adcdev.id,"smb2-test-adc");
	if((r=device_register(drv_system,&f->adcdev))!=0)goto out;
	provider=true;
	f->adc=(struct sensor_device){.name="smb2-test",.dev=&f->adcdev,.ops=&adc_ops,
		.channels=adc_channels,.nchannels=ARRAY_SIZE(adc_channels),.class=SENSOR_CLASS_POWER};
	if((r=sensor_device_register(&f->adc))!=0)goto out;
	f->irqchip.name="smb2-test";
	f->irqchip.set_type=smb2_test_irq_type;
	f->domain=irq_domain_create("smb2-test",f->tree,of_path_offset(f->tree,"/intc"),5,&f->irqchip,&irq_ops,f,NULL,0);
	if(!f->domain){r=errno?:ENOMEM;goto out;}
	power_supply_config config={.dev=&f->secondary,.of_node=&f->secondary.of,.driver_data=f};
	f->parallel=power_supply_register(&f->secondary,&parallel_desc,&config);
	if(!f->parallel){r=errno?:ENOMEM;goto out;}
	of_node charger_of={.fdt=&f->tree,.node=f->dev.of.node,.match=f->dev.of.match};
	if((r=device_fill_of_node_with_parent(&f->dev,&charger_of,of_path_offset(f->tree,"/pmic")))!=0)goto out;
	if((r=device_register(drv_system,&f->dev))!=0)goto out;
	charger_registered=true;
	f->regs[0x160b]=17;f->regs[0x1006]=3;f->regs[0x1307]=1;f->regs[0x1308]=8;
	f->regs[0x1153]=BIT(1);
	r=drv->probe(&f->dev);
	if(f->fail_irq){
		check(r==ENOENT&&f->irq_translations[0]&&!f->irq_translations[4]);
		if(!r){f->dev.status=DEVICE_STARTED;probed=true;}
		r=0;
		goto out;
	}
	check(!r);
	if(r)goto out;
	f->dev.status=DEVICE_STARTED;
	probed=true;
	check(f->irq_translations[0]&&!f->irq_translations[4]);
	check(list_count((list*)f->dev.children)==2);
	original_vbus_source=f->regs[0x1153]&BIT(1);
	original_vconn_source=f->regs[0x1368]&BIT(4);
	device*vbus=device_find_by_node(f->tree,of_path_offset(f->tree,"/pmic/charger/qcom,smb2-vbus"));
	device*vconn=device_find_by_node(f->tree,of_path_offset(f->tree,"/pmic/charger/qcom,smb2-vconn"));
	check(vbus&&vbus->parent==&f->dev&&!strcmp(vbus->driver->id,"qcom-smb2-regulator"));
	check(vconn&&vconn->parent==&f->dev&&!strcmp(vconn->driver->id,"qcom-smb2-regulator"));
	check(vbus&&driver_call_probe(vbus)==0&&!(f->regs[0x1153]&BIT(1))&&
		(f->regs[0x1368]&BIT(4))==original_vconn_source);
	check(vconn&&driver_call_probe(vconn)==0&&!(f->regs[0x1153]&BIT(1))&&(f->regs[0x1368]&BIT(4)));
	pdphy_vbus=regulator_get(&f->pdphy,"vbus");
	check(pdphy_vbus&&regulator_enable(pdphy_vbus)==0&&(f->regs[0x1140]&BIT(0)));
	check(pdphy_vbus&&regulator_disable(pdphy_vbus)==0&&!(f->regs[0x1140]&BIT(0)));
	main=power_supply_find_by_name("smb2-charger");
	check(main!=NULL);
	if(!main)goto out;
	{
		union power_supply_propval reading;
		check(!power_supply_get_property(main,POWER_SUPPLY_PROP_CURRENT_NOW,&reading)&&reading.intval==1200000);
		check(!power_supply_get_property(main,POWER_SUPPLY_PROP_VOLTAGE_NOW,&reading)&&reading.intval==5000000);
	}
	check(!smb2_test_set(main,POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,2000000)&&
		f->regs[0x1061]==40&&f->parallel_ua==1000000&&f->parallel_on&&!f->bad_order);
	check(f->parallel_uv==4200000);
	check(!smb2_test_set(main,POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE,4095000)&&
		f->parallel_uv==4095000);
	check(smb2_test_set(main,POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE,4200001)==ERANGE);
	check(smb2_test_set(main,POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,2200001)==ERANGE);
	check(smb2_test_set(main,POWER_SUPPLY_PROP_CURRENT_MAX,2750001)==ERANGE);
	f->regs[0x1006]=1;
	check(!smb2_test_set(main,POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,1800000)&&!f->parallel_on&&f->regs[0x1061]==72);
	f->regs[0x1006]=3;f->regs[0x1007]=BIT(1);
	check(!smb2_test_set(main,POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,2000000)&&!f->parallel_on&&!f->regs[0x1061]);
	f->regs[0x1007]=0;
	check(!smb2_test_set(main,POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,2000000)&&f->parallel_on);
	f->fail_parallel=true;
	check(smb2_test_set(main,POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,1800000)==EIO&&!f->parallel_on);
	f->fail_parallel=false;
	check(!smb2_test_set(main,POWER_SUPPLY_PROP_INPUT_SUSPEND,1)&&!f->parallel_on&&(f->regs[0x1340]&1));
	check(!smb2_test_set(main,POWER_SUPPLY_PROP_INPUT_SUSPEND,0)&&f->parallel_on&&!(f->regs[0x1340]&1));
	f->regs[0x160b]=0;
	check(!smb2_test_set(main,POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,1500000)&&!f->parallel_on);
	r=0;
out:
	if(pdphy_vbus)regulator_put(pdphy_vbus);
	if(charger_registered){
		check(!device_unregister(&f->dev));
		if(probed)check((f->regs[0x1153]&BIT(1))==original_vbus_source&&
			(f->regs[0x1368]&BIT(4))==original_vconn_source);
	}
	if(f->parallel)check(!power_supply_unregister(f->parallel));
	if(f->domain){check(!irq_domain_dispose_mappings(f->domain));check(!irq_domain_remove(f->domain));}
	sensor_device_unregister(&f->adc);
	if(provider)check(!device_unregister(&f->adcdev));
	if(f->spmi.registered)check(!spmi_controller_unregister(&f->spmi));
	thermal_tree_release(f->tree);
	free(f->dev.data);free(f);
	log_info("SMB2 parallel self test done: %u passed, %u failed",passed,failed);
	return r?:failed?EIO:0;
}

static int smb2_parallel_test(void){
	for(unsigned mode=0;mode<3;mode++){
		int r=smb2_parallel_case(mode);
		if(r)return r;
	}
	return 0;
}

REGISTER_DRIVER_SELFTEST(smb2_parallel,"smb2-parallel","Main charger current coordination",smb2_parallel_test,SELFTEST_DEFAULT);
