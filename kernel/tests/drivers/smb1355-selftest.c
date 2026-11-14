/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "smb1355-test"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/task/sync.h>
#include<kernel/core/regmap.h>
#include<kernel/power/power_supply.h>
#include<kernel/tests/selftest.h>

typedef struct smb_fixture{
	device dev,parent;
	fdt tree;
	uint32_t dt[768];
	uint8_t regs[0x1700];
	unsigned fault,writes,main_ua;
	bool bad_order;
}smb_fixture;

static int smb_read(void*data,uint32_t reg,uint32_t*value){
	smb_fixture*f=data;
	if(reg>=sizeof(f->regs))return ERANGE;
	*value=f->regs[reg];
	return 0;
}

static int smb_write(void*data,uint32_t reg,uint32_t value){
	smb_fixture*f=data;
	f->writes++;
	if(reg==f->fault)return EIO;
	if(reg>=sizeof(f->regs))return ERANGE;
	f->regs[reg]=value;
	return 0;
}

static int smb_main_get(power_supply*psy,enum power_supply_property prop,union power_supply_propval*val){
	smb_fixture*f=power_supply_get_drvdata(psy);
	(void)prop;
	val->intval=f->main_ua;
	return 0;
}

static int smb_main_set(power_supply*psy,enum power_supply_property prop,const union power_supply_propval*val){
	smb_fixture*f=power_supply_get_drvdata(psy);
	(void)prop;
	if(f->regs[0x1042]&1)f->bad_order=true;
	f->main_ua=val->intval;
	return 0;
}

static int smb_set(power_supply*psy,enum power_supply_property prop,int ua){
	union power_supply_propval value={.intval=ua};
	return power_supply_set_property(psy,prop,&value);
}

static int smb1355_test(void){
	static const regmap_bus bus={.read=smb_read,.write=smb_write};
	static const regmap_config config={.reg_bits=16,.val_bits=8,.reg_stride=1,.max_register=0x16ff};
	static const enum power_supply_property props[]={POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT};
	static const power_supply_desc desc={.name="smb-main-test",.properties=props,.num_properties=1,
		.get_property=smb_main_get,.set_property=smb_main_set};
	const driver*drv=driver_find_by_id("qcom-smb1355");
	smb_fixture*f=zalloc(sizeof(*f));
	regmap*map=NULL;
	power_supply*psy=NULL,*main=NULL,*held=NULL;
	unsigned passed=0,failed=0;
	int r=ENOMEM;
	bool probed=false;
	if(!f)return r;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	check(drv!=NULL);
	if(!drv)goto out;
	f->tree=f->dt;
	r=fdt_create_empty_tree(f->tree,sizeof(f->dt));
	check(!r);
	if(r)goto out;
	r=fdt_add_subnode(f->tree,0,"battery");
	check(r>=0);
	if(r<0)goto out;
	r=fdt_add_subnode(f->tree,0,"charger");
	check(r>=0);
	if(r<0)goto out;
	int battery=of_path_offset(f->tree,"/battery");
	int node=of_path_offset(f->tree,"/charger");
	if(fdt_setprop_u32(f->tree,battery,"phandle",1)||
		fdt_setprop_u32(f->tree,battery,"constant-charge-current-max-microamp",1500000)||
		fdt_setprop_u32(f->tree,battery,"constant-charge-voltage-max-microvolt",4400000))goto out;
	if(fdt_setprop_string(f->tree,node,"compatible","qcom,smb1355")||
		fdt_setprop_u32(f->tree,node,"reg",0x1000)||
		fdt_setprop_u32(f->tree,node,"qcom,parallel-mode",1)||
		fdt_setprop_u32(f->tree,node,"qcom,fcc-max-ua",1500000)||
		fdt_setprop_u32(f->tree,node,"qcom,usb-icl-ua",900000)||
		fdt_setprop_u32(f->tree,node,"monitored-battery",1))goto out;
	f->dev.of=(of_node){.fdt=&f->tree,.node=node};
	f->dev.parent=&f->parent;
	strcpy(f->dev.id,"smb1355-test");
	f->dev.data=zalloc(drv->data_size);
	check(f->dev.data!=NULL);
	if(!f->dev.data){r=ENOMEM;goto out;}
	f->regs[0x1ff]=255;
	f->regs[0x160b]=3;
	map=regmap_init(&f->parent,&bus,f,&config);
	check(map!=NULL);
	if(!map){r=errno?:ENOMEM;goto out;}
	r=drv->probe(&f->dev);
	check(!r);
	if(r)goto out;
	probed=true;
	psy=power_supply_find_by_name(f->dev.id);
	check(psy&&!(f->regs[0x1042]&1)&&f->regs[0x1061]==0);
	if(!psy)goto out;
	check(smb_set(psy,POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE,4400000)==EPERM);
	check(f->regs[0x12c0]==56&&(f->regs[0x1670]&5)==1);
	check(smb_set(psy,POWER_SUPPLY_PROP_INPUT_SUSPEND,0)==EINVAL);
	check(!smb_set(psy,POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,1012345)&&f->regs[0x1061]==40);
	check(smb_set(psy,POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,1500001)==ERANGE);
	check(smb_set(psy,POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,-1)==ERANGE);
	check(!smb_set(psy,POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,890000)&&f->regs[0x1370]==26);
	check(smb_set(psy,POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,900001)==ERANGE);
	check(!smb_set(psy,POWER_SUPPLY_PROP_INPUT_SUSPEND,0)&&(f->regs[0x1042]&1)&&(f->regs[0x1651]&1));
	check((f->regs[0x1651]&0x63)==0x61&&(f->regs[0x1653]&0x83)==0x83&&f->regs[0x1643]==1);
	check(!smb_set(psy,POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,99999)&&!(f->regs[0x1042]&1));
	f->fault=0x1042;
	check(smb_set(psy,POWER_SUPPLY_PROP_INPUT_SUSPEND,0)==EIO&&!(f->regs[0x1042]&1));
	f->fault=0;
	check(!smb_set(psy,POWER_SUPPLY_PROP_INPUT_SUSPEND,1)&&!(f->regs[0x1651]&1));
	power_supply_config main_config={.driver_data=f};
	main=power_supply_register(NULL,&desc,&main_config);
	check(main!=NULL);
	if(!main)goto out;
	check(!power_supply_set_current_split(main,psy,2000000,1000000)&&f->main_ua==1000000&&f->regs[0x1061]==40&&(f->regs[0x1042]&1));
	check(!power_supply_set_current_split(main,psy,1000000,0)&&f->main_ua==1000000&&!(f->regs[0x1042]&1)&&!f->bad_order);
	f->fault=0x1061;
	check(power_supply_set_current_split(main,psy,2000000,1000000)==EIO&&!(f->regs[0x1042]&1));
	f->fault=0;
	check(power_supply_set_current_split(main,psy,1000000,1000001)==EINVAL);
	fdt alias_tree=f->tree;
	of_node alias=f->dev.of;
	alias.fdt=&alias_tree;
	held=power_supply_get_by_node(&alias);
	check(held==psy&&power_supply_unregister(psy)==EBUSY);
	power_supply_put(held);
	held=NULL;
	r=0;
out:
	if(held)power_supply_put(held);
	if(main)check(!power_supply_unregister(main));
	if(probed)check(!drv->remove(&f->dev));
	if(map)check(!regmap_exit(map));
	free(f->dev.data);
	free(f);
	log_info("SMB1355 self test done: %u passed, %u failed",passed,failed);
	return r?:failed?EIO:0;
}

static int smb1355_missing_limits_test(void){
	static const regmap_bus bus={.read=smb_read,.write=smb_write};
	static const regmap_config config={.reg_bits=16,.val_bits=8,.reg_stride=1,.max_register=0x16ff};
	const driver*drv=driver_find_by_id("qcom-smb1355");
	smb_fixture*f=zalloc(sizeof(*f));
	regmap*map=NULL;
	power_supply*psy=NULL;
	unsigned passed=0,failed=0;
	int r=ENOMEM;
	bool probed=false;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if(!f)return r;
	check(drv!=NULL);
	if(!drv)goto out;
	f->tree=f->dt;
	if(fdt_create_empty_tree(f->tree,sizeof(f->dt))||fdt_add_subnode(f->tree,0,"charger")<0)goto out;
	int node=of_path_offset(f->tree,"/charger");
	if(fdt_setprop_string(f->tree,node,"compatible","qcom,smb1355")||
		fdt_setprop_u32(f->tree,node,"reg",0x1000))goto out;
	f->dev.of=(of_node){.fdt=&f->tree,.node=node};
	f->dev.parent=&f->parent;
	strcpy(f->dev.id,"smb1355-missing-limits");
	f->dev.data=zalloc(drv->data_size);
	if(!f->dev.data)goto out;
	f->regs[0x1ff]=255;
	map=regmap_init(&f->parent,&bus,f,&config);
	if(!map)goto out;
	r=drv->probe(&f->dev);
	check(!r);
	if(r)goto out;
	probed=true;
	psy=power_supply_find_by_name(f->dev.id);
	check(psy&&smb_set(psy,POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,1000000)==ENODEV&&
		!(f->regs[0x1042]&1));
	r=0;
out:
	if(probed)check(!drv->remove(&f->dev));
	if(map)check(!regmap_exit(map));
	free(f->dev.data);free(f);
	log_info("SMB1355 missing limits self test done: %u passed, %u failed",passed,failed);
	return r?:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(smb1355,"smb1355","Parallel charger control",smb1355_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(smb1355_missing_limits,"smb1355-missing-limits","Parallel charger safety defaults",smb1355_missing_limits_test,SELFTEST_DEFAULT);
