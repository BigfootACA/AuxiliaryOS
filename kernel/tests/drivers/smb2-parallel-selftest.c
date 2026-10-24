/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "smb2-parallel-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/soc/spmi.h>
#include<kernel/sensors/adc.h>
#include<kernel/power/power_supply.h>
#include<kernel/tests/selftest.h>

typedef struct smb2_fixture{
	device dev,bus,adcdev,secondary;
	spmi_controller spmi;
	adc_device adc;
	irq_chip irqchip;
	irq_domain*domain;
	power_supply*parallel;
	fdt tree;
	uint64_t dt[1024];
	uint8_t regs[0x1800];
	unsigned parallel_ua,parallel_uv,fault;
	bool parallel_on,bad_order,fail_parallel;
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

static int smb2_test_adc(adc_device*adc,unsigned channel,uint32_t*value){
	(void)adc;(void)channel;
	*value=0;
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

static int smb2_test_tree(smb2_fixture*f){
	int node;
	f->tree=f->dt;
	if(fdt_create_empty_tree(f->tree,sizeof(f->dt)))return EINVAL;
	const char*names[]={"pmic","adc","intc","parallel","battery"};
	for(unsigned i=0;i<ARRAY_SIZE(names);i++)if(fdt_add_subnode(f->tree,0,names[i])<0)return EINVAL;
	node=fdt_path_offset(f->tree,"/pmic");
	if(fdt_setprop_u32(f->tree,node,"reg",2)||fdt_add_subnode(f->tree,node,"charger")<0)return EINVAL;
	node=fdt_path_offset(f->tree,"/adc");
	if(fdt_setprop_u32(f->tree,node,"phandle",1)||fdt_setprop_u32(f->tree,node,"#io-channel-cells",1))return EINVAL;
	node=fdt_path_offset(f->tree,"/intc");
	if(fdt_setprop_u32(f->tree,node,"phandle",2)||fdt_setprop_u32(f->tree,node,"#interrupt-cells",1))return EINVAL;
	node=fdt_path_offset(f->tree,"/parallel");
	if(fdt_setprop_string(f->tree,node,"compatible","qcom,smb1355"))return EINVAL;
	node=fdt_path_offset(f->tree,"/battery");
	if(fdt_setprop_u32(f->tree,node,"phandle",3)||
		fdt_setprop_u32(f->tree,node,"constant-charge-current-max-microamp",2200000)||
		fdt_setprop_u32(f->tree,node,"constant-charge-voltage-max-microvolt",4200000))return EINVAL;
	node=fdt_path_offset(f->tree,"/pmic/charger");
	fdt32_t adc[]={cpu_to_fdt32(1),0,cpu_to_fdt32(1),cpu_to_fdt32(1)};
	static const char adc_names[]="usbin_i\0usbin_v";
	if(fdt_setprop_string(f->tree,node,"compatible","qcom,qpnp-smb2")||
		fdt_setprop_u32(f->tree,node,"qcom,fcc-max-ua",3100000)||
		fdt_setprop_u32(f->tree,node,"qcom,usb-icl-ua",2750000)||
		fdt_setprop_u32(f->tree,node,"qcom,fv-max-uv",4400000)||
		fdt_setprop_u32(f->tree,node,"monitored-battery",3)||
		fdt_setprop(f->tree,node,"io-channels",adc,sizeof(adc))||
		fdt_setprop(f->tree,node,"io-channel-names",adc_names,sizeof(adc_names)))return EINVAL;
	node=fdt_add_subnode(f->tree,node,"chgr");
	fdt32_t irqs[]={0,cpu_to_fdt32(1),cpu_to_fdt32(2),cpu_to_fdt32(3)};
	static const char irq_names[]="usb-plugin\0bat-ov\0wdog-bark\0usbin-icl-change";
	if(node<0||fdt_setprop_u32(f->tree,node,"reg",0x1000)||
		fdt_setprop_u32(f->tree,node,"interrupt-parent",2)||
		fdt_setprop(f->tree,node,"interrupts",irqs,sizeof(irqs))||
		fdt_setprop(f->tree,node,"interrupt-names",irq_names,sizeof(irq_names)))return EINVAL;
	f->dev.of=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/pmic/charger")};
	f->adcdev.of=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/adc")};
	f->secondary.of=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/parallel")};
	return 0;
}

static int smb2_test_set(power_supply*psy,enum power_supply_property prop,int value){
	union power_supply_propval val={.intval=value};
	return power_supply_set_property(psy,prop,&val);
}

static int smb2_parallel_test(void){
	static const spmi_controller_ops spmi_ops={.read=smb2_test_read,.write=smb2_test_write};
	static const adc_ops adc_ops={.read_raw=smb2_test_adc};
	static const driver adc_driver={.id="smb2-test-adc",.name="Charger test ADC",.type=DRIVER_GENERIC};
	static const enum power_supply_property props[]={POWER_SUPPLY_PROP_INPUT_SUSPEND,
		POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE,
		POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX};
	static const power_supply_desc parallel_desc={.name="smb2-secondary-test",.properties=props,.num_properties=ARRAY_SIZE(props),
		.get_property=smb2_test_parallel_get,.set_property=smb2_test_parallel_set};
	smb2_fixture*f=zalloc(sizeof(*f));
	const driver*drv=NULL;
	power_supply*main=NULL;
	unsigned passed=0,failed=0;
	int r=ENOMEM;
	bool probed=false,provider=false;
	if(!f)return r;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if((r=smb2_test_tree(f))!=0)goto out;
	drv=driver_find_by_node(f->tree,f->dev.of.node,&f->dev.of.match);
	if(!drv){r=ENODEV;goto out;}
	f->dev.data=zalloc(drv->data_size);
	if(!f->dev.data){r=ENOMEM;goto out;}
	strcpy(f->dev.id,"smb2-test");
	f->spmi=(spmi_controller){.dev=&f->bus,.node={.fdt=&f->tree,.node=0},.ops=&spmi_ops,.private=f};
	strcpy(f->spmi.name,"smb2-test");
	if((r=spmi_controller_register(&f->spmi))!=0)goto out;
	f->adcdev.driver=&adc_driver;f->adcdev.status=DEVICE_STARTED;
	strcpy(f->adcdev.id,"smb2-test-adc");
	if((r=device_register(drv_system,&f->adcdev))!=0)goto out;
	provider=true;
	f->adc=(adc_device){.name="smb2-test",.dev=&f->adcdev,.ops=&adc_ops,.channels=2,.resolution=12};
	if((r=adc_device_register(&f->adc))!=0)goto out;
	f->irqchip.name="smb2-test";
	f->domain=irq_domain_create("smb2-test",f->tree,fdt_path_offset(f->tree,"/intc"),4,&f->irqchip,NULL,f,NULL,0);
	if(!f->domain){r=errno?:ENOMEM;goto out;}
	power_supply_config config={.dev=&f->secondary,.of_node=&f->secondary.of,.driver_data=f};
	f->parallel=power_supply_register(&f->secondary,&parallel_desc,&config);
	if(!f->parallel){r=errno?:ENOMEM;goto out;}
	f->regs[0x160b]=17;f->regs[0x1006]=3;f->regs[0x1307]=1;f->regs[0x1308]=8;
	r=drv->probe(&f->dev);
	check(!r);
	if(r)goto out;
	probed=true;
	main=power_supply_find_by_name("smb2-charger");
	check(main!=NULL);
	if(!main)goto out;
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
	if(probed||f->dev.remove_pending)check(!drv->remove(&f->dev));
	if(f->parallel)check(!power_supply_unregister(f->parallel));
	if(f->domain){check(!irq_domain_dispose_mappings(f->domain));check(!irq_domain_remove(f->domain));}
	if(f->adc.registered)check(!adc_device_unregister(&f->adc));
	if(provider)check(!device_unregister(&f->adcdev));
	if(f->spmi.registered)check(!spmi_controller_unregister(&f->spmi));
	free(f->dev.data);free(f);
	log_info("SMB2 parallel self test done: %u passed, %u failed",passed,failed);
	return r?:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(smb2_parallel,"smb2-parallel","Main charger current coordination",smb2_parallel_test,SELFTEST_DEFAULT);
