// SPDX-License-Identifier: LGPL-3.0-or-later
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#undef TAG
#define TAG "qcom-pmic-pon-test"
#include"qcom-pmic-fixture.h"
#include<kernel/core/log.h>
#include<kernel/core/reboot.h>
#include<kernel/interaction/input/input.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>

#define PON_BASE 0x800U
#define PON_PBS  0x800U

#define PON_REV2           0x01U
#define PON_SUBTYPE        0x05U
#define PON_RT_STS         0x10U
#define PON_PS_HOLD_CTL    0x5aU
#define PON_PULL_CTL       0x70U
#define PON_DBC_CTL        0x71U
#define PON_SOFT_RB_SPARE  0x8fU

extern void qcom_pon_reboot_mode_notify(kern_reboot_notify_data*data);
extern void qcom_pon_system_reboot_notify(kern_reboot_notify_data*data);
extern void pm8941_pwrkey_reboot_notify(kern_reboot_notify_data*data);

static fdt tree;
static qcom_pmic_fixture*fixture;
static irq_domain*root;
static irq_chip pon_test_chip={.name="pon-test-intc"};
static unsigned passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
}

static int add_node(const char*parent_path,const char*name,const char*compatible){
	int parent,node;
	if((parent=of_path_offset(tree,parent_path))<0)return parent;
	if((node=fdt_add_subnode(tree,parent,name))<0)return node;
	if(fdt_setprop_string(tree,node,"compatible",compatible))return -1;
	return node;
}

static int add_reg(int node,uint32_t first,uint32_t second,bool two){
	fdt32_t reg[2]={cpu_to_fdt32(first),cpu_to_fdt32(second)};
	return fdt_setprop(tree,node,"reg",reg,two?sizeof(reg):sizeof(reg[0]));
}

static int add_irq(int node,uint32_t irq,bool code){
	if(fdt_setprop_u32(tree,node,"interrupt-parent",1)||
		fdt_setprop_u32(tree,node,"interrupts",irq))return -1;
	if(code&&fdt_setprop_u32(tree,node,"linux,code",KEY_POWER))return -1;
	return 0;
}

static int build_tree(void){
	int root_node,intc,controller,pmic,pon,node;
	if(!(tree=zalloc(16384)))return ENOMEM;
	if(fdt_create_empty_tree(tree,16384))return EIO;
	root_node=of_path_offset(tree,"/");
	if(root_node<0||(intc=fdt_add_subnode(tree,root_node,"intc"))<0)return EIO;
	if(fdt_setprop_string(tree,intc,"compatible","test,intc")||
		fdt_setprop(tree,intc,"interrupt-controller",NULL,0)||
		fdt_setprop_u32(tree,intc,"#interrupt-cells",1)||
		fdt_setprop_u32(tree,intc,"phandle",1))return EIO;
	if((controller=fdt_add_subnode(tree,root_node,"spmi@0"))<0)return EIO;
	if(fdt_setprop_u32(tree,controller,"#address-cells",1)||
		fdt_setprop_u32(tree,controller,"#size-cells",0))return EIO;
	if((pmic=fdt_add_subnode(tree,controller,"pmic@0"))<0)return EIO;
	if(add_reg(pmic,0,0,false)||
		fdt_setprop_u32(tree,pmic,"#address-cells",1)||
		fdt_setprop_u32(tree,pmic,"#size-cells",0))return EIO;
	if((pon=add_node("/spmi@0/pmic@0","pon@800","qcom,pm8998-pon"))<0||
		add_reg(pon,PON_BASE,0,false)||
		fdt_setprop_u32(tree,pon,"mode-bootloader",2)||
		fdt_setprop_u32(tree,pon,"mode-recovery",1)||
		fdt_setprop_u32(tree,pon,"mode-rtc",3))return EIO;
	{
		fdt32_t broken[2]={cpu_to_fdt32(1),cpu_to_fdt32(2)};
		if(fdt_setprop(tree,pon,"mode-broken",broken,sizeof(broken)))return EIO;
	}
	if((node=add_node("/spmi@0/pmic@0/pon@800","pwrkey","qcom,pm8941-pwrkey"))<0||
		add_irq(node,0x41,true)||fdt_setprop_u32(tree,node,"debounce",15625)||
		fdt_setprop(tree,node,"bias-pull-up",NULL,0))return EIO;
	if((node=add_node("/spmi@0/pmic@0/pon@800","resin","qcom,pm8941-resin"))<0||
		add_irq(node,0x42,false)||fdt_setprop_u32(tree,node,"debounce",15625)||
		fdt_setprop(tree,node,"bias-pull-up",NULL,0))return EIO;
	if((node=add_node("/spmi@0/pmic@0/pon@800","pwrkey-bad0","qcom,pm8941-pwrkey"))<0||
		fdt_setprop_u32(tree,node,"debounce",0))return EIO;
	if((node=add_node("/spmi@0/pmic@0/pon@800","pwrkey-bad1","qcom,pm8941-pwrkey"))<0||
		fdt_setprop_u32(tree,node,"debounce",2000001))return EIO;
	if((node=add_node("/spmi@0/pmic@0/pon@800","pwrkey-fail","qcom,pm8941-pwrkey"))<0||
		add_irq(node,0x44,false)||fdt_setprop_u32(tree,node,"debounce",15625))
		return EIO;
	if((pon=add_node("/spmi@0/pmic@0","pon@900","qcom,pm8916-pon"))<0||
		add_reg(pon,0x900,0,false)||
		fdt_setprop_u32(tree,pon,"mode-bootloader",2)||
		fdt_setprop_u32(tree,pon,"mode-recovery",1))return EIO;
	if((pon=add_node("/spmi@0/pmic@0","pon@a00","qcom,pm8941-pon"))<0||
		add_reg(pon,0xa00,0,false))return EIO;
	if((pon=add_node("/spmi@0/pmic@0","pon@b00","qcom,qpnp-power-on"))<0||
		add_reg(pon,0xb00,0x100,true)||
		fdt_setprop(tree,pon,"qcom,store-hard-reset-reason",NULL,0))return EIO;
	if((pon=add_node("/spmi@0/pmic@0","pon@e00","qcom,qpnp-power-on"))<0||
		add_reg(pon,0xe00,0x100,true)||
		fdt_setprop(tree,pon,"qcom,store-hard-reset-reason",NULL,0))return EIO;
	if((pon=add_node("/spmi@0/pmic@0","pon@c00","qcom,qpnp-power-on"))<0||
		add_reg(pon,0xc00,0x100,true)||
		fdt_setprop(tree,pon,"qcom,store-hard-reset-reason",NULL,0))return EIO;
	if((pon=add_node("/spmi@0/pmic@0","pon@d00","qcom,pm8998-pon"))<0||
		add_reg(pon,0xd00,0,false)||
		fdt_setprop(tree,pon,"qcom,system-reset",NULL,0)||
		fdt_setprop_u32(tree,pon,"mode-bootloader",2))return EIO;
	if((pon=add_node("/spmi@0/pmic@0","pon@1300","qcom,pmk8350-pon"))<0||
		add_reg(pon,0x1300,PON_PBS,true))return EIO;
	if((node=add_node("/spmi@0/pmic@0/pon@1300","pwrkey","qcom,pmk8350-pwrkey"))<0||
		add_irq(node,0x43,true))return EIO;
	if((intc=of_path_offset(tree,"/intc"))<0||
		(controller=of_path_offset(tree,"/spmi@0"))<0)return EIO;
	if(!(fixture=zalloc(sizeof(*fixture))))return ENOMEM;
	if(qcom_pmic_fixture_init(fixture,tree,controller,"pon-test"))return EIO;
	if(qcom_pmic_fixture_register(fixture))return EIO;
	if(!(root=irq_domain_create("pon-test-intc",tree,intc,128,&pon_test_chip,NULL,NULL,NULL,0)))
		return EIO;
	return 0;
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

static void drop_dev(device*dev,const driver*drv,bool started){
	if(!dev)return;
	if(started&&drv->remove)(void)drv->remove(dev);
	free(dev->data);
	free(dev);
}

static int fill8(uint16_t address,uint8_t value){
	return qcom_pmic_fixture_fill(fixture,0,address,&value,1);
}

static int read8(uint16_t address,uint8_t*value){
	return qcom_pmic_fixture_read(fixture,0,address,value,1);
}

/* Inspect the PMIC after the reboot-mode driver has handled the real restart. */
static void charger_pon_readback(kern_reboot_notify_data *notify)
{
	uint8_t value;

	if (notify->mode == REBOOT_REBOOT_WARM && !read8(PON_BASE + PON_SOFT_RB_SPARE, &value))
		log_info("charger fixture PON spare=%#x", value);
}

int charger_fixture_pon(bool has_normal)
{
	const driver *drv = driver_find_by_id("qcom-pon");
	device *dev;
	int node, r;

	if (!drv)
		return ENODEV;
	r = build_tree();
	if (r)
		return r;
	node = fdt_path_offset(tree, "/spmi@0/pmic@0/pon@800");
	if (node < 0 || fdt_setprop_u32(tree, node, "mode-rtc", 0x17) ||
	    (has_normal && fdt_setprop_u32(tree, node, "mode-normal", 0x06)))
		return EIO;
	dev = new_dev(node, drv, "charger-pon");
	if (!dev)
		return ENODEV;
	r = drv->probe(dev);
	if (!r)
		r = fill8(PON_BASE + PON_SOFT_RB_SPARE, 0x01);
	if (!r)
		r = kern_reboot_notify_register(REBOOT_PRIO_PRE, charger_pon_readback, NULL);
	return r;
}

static bool saw_event(qcom_pmic_fixture_event_type type,uint16_t address){
	for(size_t i=0;i<fixture->event_count;i++)
		if(fixture->events[i].type==type&&fixture->events[i].address==address)
			return true;
	return false;
}

static void notify_reason(device*dev,kern_reboot_mode mode,const char*arg){
	qcom_pon_reboot_mode_notify(&(kern_reboot_notify_data){
		.mode=mode,.arg=arg,.len=strlen(arg),.data=dev->data,
	});
}

static int wait_key(input_dev*dev,unsigned code,int value){
	input_event_data events[16];
	selftest_wait_loop_state("power key event is delivered","code=%u value=%d matching_event=0",code,value){
		size_t count=input_fetch_events(dev,events,ARRAY_SIZE(events));
		for(size_t i=0;i<count;i++)
			if(events[i].type==EV_KEY&&events[i].code==code&&
				events[i].value==value)return 0;
		task_msleep(2);
	}
}

static int test_reason(void){
	const driver*drv=driver_find_by_id("qcom-pon");
	device*pm8998=NULL,*pm8916=NULL,*pm8941=NULL;
	device*qpnp2=NULL,*qpnp1=NULL,*qpnp8=NULL,*fail=NULL;
	uint8_t value;
	int pmic,node,r=EIO;
	if(!drv||(pmic=of_path_offset(tree,"/spmi@0/pmic@0"))<0)goto out;
	if(fill8(0x801,0)||fill8(0x805,4)||fill8(0xb05,4)||
		fill8(0xe05,1)||fill8(0xc05,8)||fill8(0xd01,0))goto out;
	if((node=of_path_offset(tree,"/spmi@0/pmic@0/pon@800"))<0||
		!(pm8998=new_dev(node,drv,"pon-pm8998")))goto out;
	check(drv->probe(pm8998)==0,"probe a GEN2 PON provider");
	if(fill8(0x88f,0x01))goto out;
	notify_reason(pm8998,REBOOT_REBOOT_COLD,"bootloader");
	check(!read8(0x88f,&value)&&value==0x05,
		"store bootloader in the GEN2 reason field and keep bit 0");
	notify_reason(pm8998,REBOOT_REBOOT_WARM,"rtc");
	check(!read8(0x88f,&value)&&value==0x07,
		"store the rtc reason on a warm reboot");
	notify_reason(pm8998,REBOOT_REBOOT_WARM,"normal");
	check(!read8(0x88f,&value)&&value==0x07,
		"leave the reason untouched for an unknown command");
	notify_reason(pm8998,REBOOT_POWER_OFF,"bootloader");
	check(!read8(0x88f,&value)&&value==0x07,
		"do not rewrite the reason on power off");
	notify_reason(pm8998,REBOOT_REBOOT_COLD,"broken");
	check(!read8(0x88f,&value)&&value==0x07,
		"ignore a reboot mode property with the wrong length");
	if((node=of_path_offset(tree,"/spmi@0/pmic@0/pon@900"))<0||
		!(pm8916=new_dev(node,drv,"pon-pm8916")))goto out;
	check(drv->probe(pm8916)==0,"probe a GEN1 PON provider");
	if(fill8(0x98f,0x03))goto out;
	notify_reason(pm8916,REBOOT_REBOOT_COLD,"bootloader");
	check(!read8(0x98f,&value)&&value==0x0b,
		"store bootloader in the GEN1 reason field and keep two bits");
	notify_reason(pm8916,REBOOT_REBOOT_COLD,"recovery");
	check(!read8(0x98f,&value)&&value==0x07,
		"store recovery in the GEN1 reason field");
	if((node=of_path_offset(tree,"/spmi@0/pmic@0/pon@a00"))<0||
		!(pm8941=new_dev(node,drv,"pon-pm8941")))goto out;
	check(drv->probe(pm8941)==0,"probe a PON provider without reason bits");
	if(fill8(0xa8f,0xaa))goto out;
	notify_reason(pm8941,REBOOT_REBOOT_COLD,"bootloader");
	check(!read8(0xa8f,&value)&&value==0xaa,
		"leave the spare register alone without a reason field");
	if((node=of_path_offset(tree,"/spmi@0/pmic@0/pon@b00"))<0||
		!(qpnp2=new_dev(node,drv,"pon-qpnp-gen2")))goto out;
	check(drv->probe(qpnp2)==0,
		"derive the GEN2 reason shift from the qpnp subtype");
	if(fill8(0xb8f,0))goto out;
	notify_reason(qpnp2,REBOOT_REBOOT_COLD,"bootloader");
	check(!read8(0xb8f,&value)&&value==0x04,
		"store the qpnp GEN2 bootloader reason");
	notify_reason(qpnp2,REBOOT_REBOOT_COLD,"keys-clear");
	check(!read8(0xb8f,&value)&&value==0x0c,
		"store a platform qpnp reason");
	if((node=of_path_offset(tree,"/spmi@0/pmic@0/pon@e00"))<0||
		!(qpnp1=new_dev(node,drv,"pon-qpnp-gen1")))goto out;
	check(drv->probe(qpnp1)==0,
		"derive the GEN1 reason shift from the qpnp subtype");
	if(fill8(0xe8f,0))goto out;
	notify_reason(qpnp1,REBOOT_REBOOT_COLD,"bootloader");
	check(!read8(0xe8f,&value)&&value==0x08,
		"store the qpnp GEN1 bootloader reason");
	if((node=of_path_offset(tree,"/spmi@0/pmic@0/pon@c00"))<0||
		!(qpnp8=new_dev(node,drv,"pon-qpnp-gen3")))goto out;
	check(drv->probe(qpnp8)==ENODEV,
		"reject an unsupported qpnp PON subtype");
	if((node=of_path_offset(tree,"/spmi@0/pmic@0/pon@d00"))<0||
		!(fail=new_dev(node,drv,"pon-fail")))goto out;
	check(!kern_reboot_notify_register(
		REBOOT_PRIO_EARLY,qcom_pon_reboot_mode_notify,fail->data),
		"pre-register a duplicate early PON notifier");
	check(drv->probe(fail)==EEXIST,
		"reject a duplicate early PON notifier during probe");
	check(kern_reboot_notify_unregister(
		REBOOT_PRIO_PRE,qcom_pon_system_reboot_notify,fail->data)==ENOENT,
		"unregister the PON system notifier after a failed probe");
	check(kern_reboot_notify_unregister(
		REBOOT_PRIO_EARLY,qcom_pon_reboot_mode_notify,fail->data)==0,
		"drop the pre-registered early PON notifier");
	r=0;
out:
	drop_dev(fail,drv,false);
	drop_dev(qpnp8,drv,false);
	drop_dev(qpnp1,drv,qpnp1!=NULL);
	drop_dev(qpnp2,drv,qpnp2!=NULL);
	drop_dev(pm8941,drv,pm8941!=NULL);
	drop_dev(pm8916,drv,pm8916!=NULL);
	drop_dev(pm8998,drv,pm8998!=NULL);
	return r;
}

static bool irq_has_action(unsigned irq){
	irq_stat stat;
	unsigned cursor=0;
	while(irq_stat_next(&cursor,&stat))
		if(stat.irq==irq)return true;
	return false;
}

static int test_key(void){
	const driver*drv=driver_find_by_id("pm8941-pwrkey");
	device*key=NULL,*resin=NULL,*gen3=NULL,*bad0=NULL,*bad1=NULL,*fail=NULL;
	input_dev*key_input=NULL,*resin_input=NULL,*gen3_input=NULL;
	input_event_data events[8];
	irq_type type;
	unsigned irq,key_irq=0,resin_irq=0,gen3_irq=0;
	uint8_t value;
	int node,r=EIO;
	if(!drv)goto out;
	if((node=of_path_offset(tree,"/spmi@0/pmic@0/pon@800/pwrkey-fail"))<0||
		!(fail=new_dev(node,drv,"pwrkey-fail")))goto out;
	check(!kern_reboot_notify_register(
		REBOOT_PRIO_PRE,pm8941_pwrkey_reboot_notify,fail->data),
		"pre-register a duplicate pwrkey notifier");
	if(of_irq_get(&fail->of,0,&irq,&type))goto out;
	check(drv->probe(fail)==EEXIST,
		"reject a duplicate pwrkey notifier during probe");
	check(!input_find_device("pm8941_pwrkey"),
		"unregister the input device after a failed probe");
	check(!irq_has_action(irq),"release the pwrkey IRQ after a failed probe");
	check(kern_reboot_notify_unregister(
		REBOOT_PRIO_PRE,pm8941_pwrkey_reboot_notify,fail->data)==0,
		"leave the pre-existing pwrkey notifier to its owner");
	drop_dev(fail,drv,false),fail=NULL;

	if(fill8(0x801,0)||fill8(0x805,4)||fill8(0x870,0)||
		fill8(0x871,0)||fill8(0x810,0))goto out;
	if((node=of_path_offset(tree,"/spmi@0/pmic@0/pon@800/pwrkey"))<0||
		!(key=new_dev(node,drv,"pwrkey")))goto out;
	check(drv->probe(key)==0,"probe a GEN2 power key");
	check(of_irq_get(&key->of,0,&key_irq,&type)==0,"resolve the power-key IRQ");
	check(!read8(0x871,&value)&&value==8,
		"program the power-key debounce from the requested time");
	check(!read8(0x870,&value)&&(value&BIT(1)),
		"enable the power-key pull-up");
	key_input=input_find_device("pm8941_pwrkey");
	check(key_input!=NULL,"publish the power key as an input device");
	if(key_input){
		if(fill8(0x810,BIT(0)))goto out;
		check(irq_dispatch_domain(root,0x41,0),
			"deliver the power-key press IRQ");
		check(!wait_key(key_input,KEY_POWER,1),
			"report a single power-key press");
		if(fill8(0x810,0))goto out;
		task_msleep(30);
		check(irq_dispatch_domain(root,0x41,0),
			"deliver the power-key release IRQ");
		check(!wait_key(key_input,KEY_POWER,0),
			"report the power-key release after the debounce window");
	}

	if((node=of_path_offset(tree,"/spmi@0/pmic@0/pon@800/resin"))<0||
		!(resin=new_dev(node,drv,"resin")))goto out;
	check(drv->probe(resin)==0,"probe a GEN2 resin key");
	check(of_irq_get(&resin->of,0,&resin_irq,&type)==0,
		"resolve the resin IRQ");
	resin_input=input_find_device("pm8941_resin");
	check(resin_input!=NULL,"publish resin with its own input device");
	if(resin_input){
		if(fill8(0x810,BIT(1)))goto out;
		check(irq_dispatch_domain(root,0x42,0),"deliver the resin IRQ");
		check(!wait_key(resin_input,KEY_POWER,1),
			"report a resin press");
		check(key_input&&input_fetch_events(key_input,events,
			ARRAY_SIZE(events))==0,
			"keep the power key quiet while resin is pressed");
		if(fill8(0x810,0))goto out;
		task_msleep(30);
		irq_dispatch_domain(root,0x42,0);
	}

	if((node=of_path_offset(tree,"/spmi@0/pmic@0/pon@800/pwrkey-bad0"))<0||
		!(bad0=new_dev(node,drv,"pwrkey-bad0")))goto out;
	check(drv->probe(bad0)==EINVAL,"reject a zero debounce time");
	if((node=of_path_offset(tree,"/spmi@0/pmic@0/pon@800/pwrkey-bad1"))<0||
		!(bad1=new_dev(node,drv,"pwrkey-bad1")))goto out;
	check(drv->probe(bad1)==EINVAL,
		"reject a debounce time above two seconds");

	if(fill8(0x85a,0)||fill8(0x85b,0))goto out;
	pm8941_pwrkey_reboot_notify(&(kern_reboot_notify_data){
		.mode=REBOOT_REBOOT_WARM,.data=key->data,
	});
	check(!read8(0x85a,&value)&&value==(BIT(7)|1),
		"program a warm PS_HOLD reset");
	pm8941_pwrkey_reboot_notify(&(kern_reboot_notify_data){
		.mode=REBOOT_REBOOT_COLD,.data=key->data,
	});
	check(!read8(0x85a,&value)&&value==(BIT(7)|7),
		"program a hard PS_HOLD reset");
	pm8941_pwrkey_reboot_notify(&(kern_reboot_notify_data){
		.mode=REBOOT_POWER_OFF,.data=key->data,
	});
	check(!read8(0x85a,&value)&&value==(BIT(7)|4),
		"program a PS_HOLD shutdown");

	if(fill8(0x1305,8)||fill8(0x1310,0)||
		fill8(0x871,5)||fill8(0x1371,3))goto out;
	qcom_pmic_fixture_clear_events(fixture);
	if((node=of_path_offset(tree,"/spmi@0/pmic@0/pon@1300/pwrkey"))<0||
		!(gen3=new_dev(node,drv,"pwrkey-gen3")))goto out;
	check(drv->probe(gen3)==0,"probe a gen3 power key");
	check(saw_event(QCOM_PMIC_FIXTURE_READ,0x871)&&
		!saw_event(QCOM_PMIC_FIXTURE_READ,0x1371),
		"read the gen3 debounce from the PON PBS address");
	check(of_irq_get(&gen3->of,0,&gen3_irq,&type)==0,
		"resolve the gen3 power-key IRQ");
	gen3_input=input_find_device("pmic_pwrkey");
	check(gen3_input!=NULL,"publish the gen3 power key");
	if(gen3_input){
		if(fill8(0x1310,BIT(7)))goto out;
		check(irq_dispatch_domain(root,0x43,0),
			"deliver the gen3 power-key press IRQ");
		check(!wait_key(gen3_input,KEY_POWER,1),
			"report a gen3 power-key press");
		if(fill8(0x1310,0))goto out;
		selftest_wait_loop("gen3 power key release IRQ is handled"){
			if(irq_dispatch_domain(root,0x43,0))break;
			task_msleep(10);
		}
		check(!wait_key(gen3_input,KEY_POWER,0),
			"report a gen3 power-key release");
	}
	qcom_pmic_fixture_clear_events(fixture);
	pm8941_pwrkey_reboot_notify(&(kern_reboot_notify_data){
		.mode=REBOOT_REBOOT_WARM,.data=gen3->data,
	});
	check(!saw_event(QCOM_PMIC_FIXTURE_WRITE,0x840)&&
		!saw_event(QCOM_PMIC_FIXTURE_WRITE,0x841)&&
		!saw_event(QCOM_PMIC_FIXTURE_WRITE,0x842)&&
		!saw_event(QCOM_PMIC_FIXTURE_WRITE,0x843)&&
		!saw_event(QCOM_PMIC_FIXTURE_WRITE,0x135a)&&
		!saw_event(QCOM_PMIC_FIXTURE_WRITE,0x135b),
		"leave the gen3 PBS reset configuration untouched");
	r=0;
out:
	if(key&&drv->remove){
		(void)drv->remove(key);
		check(!input_find_device("pm8941_pwrkey"),
			"unregister the power key on remove");
		check(!key_irq||!irq_has_action(key_irq),
			"release the power-key IRQ on remove");
	}
	if(resin&&drv->remove){
		(void)drv->remove(resin);
		check(!resin_irq||!irq_has_action(resin_irq),
			"release the resin IRQ on remove");
	}
	if(gen3&&drv->remove){
		(void)drv->remove(gen3);
		check(!gen3_irq||!irq_has_action(gen3_irq),
			"release the gen3 power-key IRQ on remove");
	}
	drop_dev(gen3,drv,false);
	drop_dev(resin,drv,false);
	drop_dev(key,drv,false);
	drop_dev(bad1,drv,false);
	drop_dev(bad0,drv,false);
	return r;
}

static int qcom_pmic_pon_test(void){
	int r=EIO;
	if(build_tree())goto out;
	tree=of_path_offset(tree,"/")>=0?tree:NULL;
	if(!tree)goto out;
	if((r=test_reason()))goto out;
	if((r=test_key()))goto out;
	r=failed?EIO:0;
out:
	if(fixture&&fixture->registered)qcom_pmic_fixture_unregister(fixture);
	free(fixture);
	free(tree);
	log_info("Qualcomm PMIC PON: %u passed, %u failed",passed,failed);
	return r;
}

REGISTER_DRIVER_SELFTEST(
	qcom_pmic_pon,"qcom-pmic-pon",
	"Qualcomm PMIC PON power/resin keys and reboot reason",
	qcom_pmic_pon_test,SELFTEST_DEFAULT
);
