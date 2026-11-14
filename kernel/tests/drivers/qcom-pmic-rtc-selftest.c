// SPDX-License-Identifier: LGPL-3.0-or-later
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<time.h>
#include<libfdt.h>
#include<efi/efi_spec.h>
#include<kernel/core/fdt.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/reboot.h>
#include<kernel/firmware/efi-rt.h>
#include<kernel/storage/eeprom.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/time/rtc.h>
#include<kernel/power/wakeup.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/power/suspend-private.h"
#undef TAG
#define TAG "qcom-pmic-rtc-test"
#include"qcom-pmic-fixture.h"

#define RTC_BASE   0x6000U
#define RTC_CTRL   0x6046U
#define RTC_WRITE  0x6040U
#define RTC_READ   0x6048U
#define ALARM_RW   0x6140U
#define ALARM_CTRL 0x6146U
#define ALARM_STS  0x6148U
#define CELL_PHANDLE      0x100U
#define BAD_CELL_PHANDLE  0x101U

extern void pm8xxx_rtc_reboot_notify(kern_reboot_notify_data*data);
extern const rtc_ops pm8xxx_ops;
extern void rtc_ipcbus_test_flush_alarm(void);
extern bool pm8xxx_test_alarm_irq(device*dev);

typedef struct rtc_nvmem{
	uint8_t data[32];
	unsigned reads;
	unsigned writes;
}rtc_nvmem;

typedef struct rtc_carry{
	bool active;
	bool pending;
	unsigned reads4;
	unsigned reads1;
}rtc_carry;

static fdt tree;
static qcom_pmic_fixture*fixture;
static irq_domain*root;
static irq_type rtc_test_irq_type;
static int rtc_test_type_error;

static int rtc_test_set_type(irq_data*data,irq_type type){
	(void)data;
	if(rtc_test_type_error)return rtc_test_type_error;
	rtc_test_irq_type=type;
	return 0;
}

static irq_chip rtc_test_chip={
	.name="rtc-test-intc",
	.set_type=rtc_test_set_type,
};

typedef struct pm8xxx_alarm_race{
	device*dev;
	completion entered,release,done;
	bool fired;
}pm8xxx_alarm_race;

static void pm8xxx_alarm_race_hook(void*priv){
	pm8xxx_alarm_race*race=priv;
	complete(&race->entered);
	wait_for_completion(&race->release);
}

static int pm8xxx_alarm_race_worker(void*priv){
	pm8xxx_alarm_race*race=priv;
	race->fired=pm8xxx_test_alarm_irq(race->dev);
	complete(&race->done);
	return 0;
}

static int pm8xxx_alarm_race_run(device*dev,rtc_alarm*next,
	uint64_t generation,pm8xxx_alarm_race*race){
	int r;
	race->dev=dev;
	completion_init(&race->entered,"pm8xxx-alarm-race-entered");
	completion_init(&race->release,"pm8xxx-alarm-race-release");
	completion_init(&race->done,"pm8xxx-alarm-race-done");
	rtc_alarm_test_set_notify_hook(pm8xxx_alarm_race_hook,race);
	task*worker=task_create_kernel_ex("pm8xxx-alarm-race",
		pm8xxx_alarm_race_worker,race,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)){
		if(worker)task_free(worker);
		rtc_alarm_test_set_notify_hook(NULL,NULL);
		return ENOMEM;
	}
	if((r=selftest_wait_completion(&race->entered)))goto fail;
	if((r=rtc_set_alarm_tagged(next,generation,NULL)))goto fail;
	complete_all(&race->release);
	task_join(worker,NULL);
	rtc_alarm_test_set_notify_hook(NULL,NULL);
	return race->fired?0:EIO;
fail:
	complete_all(&race->release);
	task_join(worker,NULL);
	rtc_alarm_test_set_notify_hook(NULL,NULL);
	return r;
}

static int rtc_test_irq_translate(
	irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type
){
	(void)domain;
	if(!spec||!hwirq||!type||spec->param_count!=2)return EINVAL;
	*hwirq=spec->param[0];
	*type=(irq_type)spec->param[1];
	return *hwirq<128?0:ERANGE;
}

static const irq_domain_ops rtc_test_irq_ops={
	.translate=rtc_test_irq_translate,
};
static rtc_nvmem nvmem;
static rtc_carry*carry;
static eeprom_device eeprom;
static uint8_t rtc_shadow[4];
static bool rtc_shadow_mid;
static device*host_rtc;
static bool host_rtc_detached;
static unsigned passed,failed;
static bool wake_checked,deadline_checked;

/* Only the primary RTC registers a wake IRQ, and only with the s2idle backend. */
static bool wake_expected(void){
	return host_rtc_detached&&suspend_wake_irq_configured();
}

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
}

static int rtc_test_read(
	spmi_controller*controller,uint8_t opcode,uint8_t sid,
	uint16_t address,uint8_t*buffer,size_t length
){
	(void)opcode;
	if(carry&&carry->active&&address==RTC_READ){
		if(length==4){
			carry->reads4++;
			if(carry->pending&&carry->reads4==1)memset(buffer,0xff,length);
			else buffer[0]=0,buffer[1]=0,buffer[2]=1,buffer[3]=0;
			return 0;
		}
		if(length==1){
			carry->reads1++,buffer[0]=0;
			return 0;
		}
	}
	return qcom_pmic_fixture_read(controller->private,sid,address,buffer,length);
}

static unsigned observer_writes,counter_page_writes;
static int rtc_test_write(
	spmi_controller*controller,uint8_t opcode,uint8_t sid,
	uint16_t address,const uint8_t*buffer,size_t length
){
	uint8_t readback[4];
	int r;
	(void)opcode;
	if(address>=0x6100&&address<0x6300)observer_writes++;
	if(address>=0x6100&&address<0x6200)counter_page_writes++;
	if(address==RTC_WRITE){
		if(length==1&&!rtc_shadow_mid)
			qcom_pmic_fixture_read(
				controller->private,sid,RTC_READ,rtc_shadow,4
			);
		if(length==1)rtc_shadow[0]=buffer[0];
	}else if(address==RTC_WRITE+1&&length==3){
		memcpy(rtc_shadow+1,buffer,3);
		rtc_shadow_mid=true;
	}
	if((r=qcom_pmic_fixture_fill(
		controller->private,sid,address,buffer,length
	))!=0)return r;
	if(address==RTC_WRITE||(address==RTC_WRITE+1&&length==3)){
		memcpy(readback,rtc_shadow,sizeof(readback));
		r=qcom_pmic_fixture_fill(
			controller->private,sid,RTC_READ,readback,sizeof(readback)
		);
		if(address==RTC_WRITE&&rtc_shadow_mid)rtc_shadow_mid=false;
	}
	return r;
}

static bool observer_fixture,observer_alarm_owned;
static bool rtc_owner(spmi_controller*c,uint8_t sid,uint16_t address){
	(void)c;(void)sid;
	if(!observer_fixture)return true;
	if((address&0xff00U)==0x6200U)return observer_alarm_owned;
	return (address&0xff00U)!=0x6100U;
}
static bool rtc_observable(spmi_controller*c,uint8_t sid,uint16_t address){
	(void)c;
	return !sid&&address==0x6100;
}

static const spmi_controller_ops rtc_test_ops={
	.address_owned=rtc_owner,
	.address_observable=rtc_observable,
	.read=rtc_test_read,
	.write=rtc_test_write,
};

static int nvmem_read(eeprom_device*dev,uint32_t offset,void*buf,size_t len){
	(void)dev;
	if(offset>sizeof(nvmem.data)||len>sizeof(nvmem.data)-offset)return ERANGE;
	nvmem.reads++;
	memcpy(buf,nvmem.data+offset,len);
	return 0;
}

static int nvmem_write(eeprom_device*dev,uint32_t offset,const void*buf,size_t len){
	(void)dev;
	if(offset>sizeof(nvmem.data)||len>sizeof(nvmem.data)-offset)return ERANGE;
	nvmem.writes++;
	memcpy(nvmem.data+offset,buf,len);
	return 0;
}

static const eeprom_ops nvmem_ops={.read=nvmem_read,.write=nvmem_write};

static int add_node(const char*parent_path,const char*name,const char*compatible){
	int parent,node;
	if((parent=of_path_offset(tree,parent_path))<0)return parent;
	if((node=fdt_add_subnode(tree,parent,name))<0)return node;
	if(fdt_setprop_string(tree,node,"compatible",compatible))return -1;
	return node;
}

static int add_irq(int node,uint32_t irq,irq_type type){
	fdt32_t cells[2]={cpu_to_fdt32(irq),cpu_to_fdt32(type)};
	if(fdt_setprop_u32(tree,node,"interrupt-parent",1)||
		fdt_setprop(tree,node,"interrupts",cells,sizeof(cells)))return -1;
	return 0;
}

static int add_reg(int node,uint32_t first,uint32_t second,bool two){
	fdt32_t reg[2]={cpu_to_fdt32(first),cpu_to_fdt32(second)};
	return fdt_setprop(tree,node,"reg",reg,two?sizeof(reg):sizeof(reg[0]));
}

static int add_cell(int layout,const char*name,uint32_t offset,
	uint32_t size,uint32_t phandle){
	int node;
	if((node=fdt_add_subnode(tree,layout,name))<0)return node;
	if(add_reg(node,offset,size,true)||
		fdt_setprop_u32(tree,node,"phandle",phandle)||
		fdt_setprop_u32(tree,node,"#nvmem-cell-cells",0))return -1;
	return node;
}

static int add_offset_cell(int node,uint32_t phandle){
	fdt32_t reference=cpu_to_fdt32(phandle);
	if(fdt_setprop(tree,node,"nvmem-cells",&reference,sizeof(reference))||
		fdt_setprop_string(tree,node,"nvmem-cell-names","offset"))return -1;
	return 0;
}

static int add_qpnp(const char*name,uint16_t base,uint16_t alarm_base,
	bool writable,uint32_t irq);
static int add_qpnp_bad(const char*name,uint16_t base);

static int build_tree(void){
	int intc,controller,pmic,eeprom_node,layout,node;
	if(!(tree=zalloc(32768)))return ENOMEM;
	if(fdt_create_empty_tree(tree,32768))return EIO;
	if((intc=fdt_add_subnode(tree,0,"intc"))<0||
		fdt_setprop_string(tree,intc,"compatible","test,intc")||
		fdt_setprop(tree,intc,"interrupt-controller",NULL,0)||
		fdt_setprop_u32(tree,intc,"#interrupt-cells",2)||
		fdt_setprop_u32(tree,intc,"phandle",1))return EIO;
	if((controller=fdt_add_subnode(tree,0,"spmi@0"))<0||
		fdt_setprop_u32(tree,controller,"#address-cells",1)||
		fdt_setprop_u32(tree,controller,"#size-cells",0))return EIO;
	if((pmic=fdt_add_subnode(tree,controller,"pmic@0"))<0||
		add_reg(pmic,0,0,false)||
		fdt_setprop_u32(tree,pmic,"#address-cells",1)||
		fdt_setprop_u32(tree,pmic,"#size-cells",0))return EIO;
	if((eeprom_node=fdt_add_subnode(tree,0,"eeprom"))<0||
		(layout=fdt_add_subnode(tree,eeprom_node,"nvmem-layout"))<0||
		fdt_setprop_string(tree,layout,"compatible","fixed-layout")||
		fdt_setprop_u32(tree,layout,"#address-cells",1)||
		fdt_setprop_u32(tree,layout,"#size-cells",1))return EIO;
	if(add_cell(layout,"offset@0",0,4,CELL_PHANDLE)<0||
		add_cell(layout,"offset-bad@4",4,2,BAD_CELL_PHANDLE)<0)return EIO;

	if((node=add_node("/spmi@0/pmic@0","rtc-carry","qcom,pm8941-rtc"))<0||
		add_reg(node,RTC_BASE,0,false)||
		fdt_setprop(tree,node,"qcom,no-alarm",NULL,0))return EIO;
	if((node=add_node("/spmi@0/pmic@0","rtc-main","qcom,pm8941-rtc"))<0||
		add_reg(node,RTC_BASE,0,false)||
		add_irq(node,0x51,IRQ_TYPE_NONE)||
		fdt_setprop(tree,node,"allow-set-time",NULL,0))return EIO;
	if((node=add_node("/spmi@0/pmic@0","rtc-no-alarm","qcom,pmk8350-rtc"))<0||
		add_reg(node,RTC_BASE,0,false)||
		fdt_setprop(tree,node,"allow-set-time",NULL,0)||
		fdt_setprop(tree,node,"qcom,no-alarm",NULL,0))return EIO;
	if((node=add_node("/spmi@0/pmic@0","rtc-offset","qcom,pm8941-rtc"))<0||
		add_reg(node,RTC_BASE,0,false)||
		add_irq(node,0x52,IRQ_TYPE_LEVEL_HIGH)||
		add_offset_cell(node,CELL_PHANDLE))return EIO;
	if((node=add_node("/spmi@0/pmic@0","rtc-offset-bad","qcom,pm8941-rtc"))<0||
		add_reg(node,RTC_BASE,0,false)||
		fdt_setprop(tree,node,"qcom,no-alarm",NULL,0)||
		add_offset_cell(node,BAD_CELL_PHANDLE))return EIO;
	if((node=add_node("/spmi@0/pmic@0","rtc-uefi","qcom,pm8941-rtc"))<0||
		add_reg(node,RTC_BASE,0,false)||
		fdt_setprop(tree,node,"qcom,no-alarm",NULL,0)||
		fdt_setprop(tree,node,"qcom,uefi-rtc-info",NULL,0))return EIO;
	if((node=add_node("/spmi@0/pmic@0","rtc-wake","qcom,pm8941-rtc"))<0||
		add_reg(node,RTC_BASE,0,false)||
		add_irq(node,0x57,IRQ_TYPE_EDGE_RISING)||
		fdt_setprop(tree,node,"wakeup-source",NULL,0))return EIO;
	if((node=add_node("/spmi@0/pmic@0","rtc-wake-k","qcom,pmk8350-rtc"))<0||
		add_reg(node,0x6100,0x6200,true)||
		add_irq(node,0x58,IRQ_TYPE_EDGE_RISING))return EIO;
	if((node=add_node("/spmi@0/pmic@0","rtc-observer","qcom,pmk8350-rtc"))<0||
		add_reg(node,0x6100,0x6200,true)||add_irq(node,0x56,IRQ_TYPE_EDGE_RISING))return EIO;
	if(add_qpnp("qpnp-rtc@6000",0x6000,0x6100,true,0x53)<0||
		add_qpnp("qpnp-rtc-ro@8000",0x8000,0x8100,false,0x54)<0||
		add_qpnp_bad("qpnp-rtc-bad@7000",0x7000)<0)return EIO;
	return 0;
}

static int add_qpnp(const char*name,uint16_t base,uint16_t alarm_base,
	bool writable,uint32_t irq){
	char path[96],child[24];
	int node,parent;
	snprintf(path,sizeof(path),"/spmi@0/pmic@0/%s",name);
	if((node=add_node("/spmi@0/pmic@0",name,"qcom,qpnp-rtc"))<0||
		fdt_setprop_u32(tree,node,"#address-cells",1)||
		fdt_setprop_u32(tree,node,"#size-cells",0))return node;
	if(writable&&fdt_setprop_u32(tree,node,"qcom,qpnp-rtc-write",1))return -1;
	if((parent=of_path_offset(tree,path))<0)return parent;
	snprintf(child,sizeof(child),"rtc@%x",base);
	if((node=fdt_add_subnode(tree,parent,child))<0||
		add_reg(node,base,0,false))return -1;
	snprintf(child,sizeof(child),"alarm@%x",alarm_base);
	if((node=fdt_add_subnode(tree,parent,child))<0||
		add_reg(node,alarm_base,0,false)||
		add_irq(node,irq,IRQ_TYPE_NONE))return -1;
	return parent;
}

static int add_qpnp_bad(const char*name,uint16_t base){
	char path[96],child[24];
	int node,parent;
	snprintf(path,sizeof(path),"/spmi@0/pmic@0/%s",name);
	if((node=add_node("/spmi@0/pmic@0",name,"qcom,qpnp-rtc"))<0||
		add_reg(node,base,0,false)||
		fdt_setprop_u32(tree,node,"#address-cells",1)||
		fdt_setprop_u32(tree,node,"#size-cells",0))return node;
	if((parent=of_path_offset(tree,path))<0)return parent;
	snprintf(child,sizeof(child),"rtc@%x",base);
	if((node=fdt_add_subnode(tree,parent,child))<0||
		add_reg(node,base,0,false))return -1;
	return parent;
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

static int fill(uint16_t address,const void*buffer,size_t length){
	return qcom_pmic_fixture_fill(fixture,0,address,buffer,length);
}

static int fill8(uint16_t address,uint8_t value){
	return fill(address,&value,1);
}

static int read(uint16_t address,void*buffer,size_t length){
	return qcom_pmic_fixture_read(fixture,0,address,buffer,length);
}

static uint32_t get_le32(const uint8_t*value){
	return (uint32_t)value[0]|(uint32_t)value[1]<<8|
		(uint32_t)value[2]<<16|(uint32_t)value[3]<<24;
}

static void put_le32(uint8_t*value,uint32_t data){
	value[0]=(uint8_t)data,value[1]=(uint8_t)(data>>8);
	value[2]=(uint8_t)(data>>16),value[3]=(uint8_t)(data>>24);
}

static int fill32(uint16_t address,uint32_t value){
	uint8_t bytes[4];
	put_le32(bytes,value);
	return fill(address,bytes,sizeof(bytes));
}

static int read32(uint16_t address,uint32_t*value){
	uint8_t bytes[4];
	int r;
	if((r=read(address,bytes,sizeof(bytes)))!=0)return r;
	*value=get_le32(bytes);
	return 0;
}

static bool saw_event(qcom_pmic_fixture_event_type type,uint16_t address){
	for(size_t i=0;i<fixture->event_count;i++)
		if(fixture->events[i].type==type&&fixture->events[i].address==address)
			return true;
	return false;
}

static unsigned writes_at(uint16_t address){
	unsigned count=0;
	for(size_t i=0;i<fixture->event_count;i++){
		qcom_pmic_fixture_event*event=&fixture->events[i];
		if(event->type==QCOM_PMIC_FIXTURE_WRITE&&event->address==address)
			count++;
	}
	return count;
}

static bool write_sequence(uint16_t write_reg){
	unsigned first=UINT_MAX,second=UINT_MAX,third=UINT_MAX;
	for(size_t i=0;i<fixture->event_count;i++){
		qcom_pmic_fixture_event*event=&fixture->events[i];
		if(event->type!=QCOM_PMIC_FIXTURE_WRITE)continue;
		if(event->address==write_reg&&event->length==1){
			if(first==UINT_MAX)first=i;
			else third=i;
		}else if(event->address==write_reg+1&&event->length==3)
			second=i;
	}
	return first<second&&second<third;
}

static bool near_seconds(uint64_t expected,int64_t actual){
	return actual>=(int64_t)expected&&actual<=(int64_t)expected+3;
}

static bool irq_has_action(unsigned irq){
	irq_stat stat;
	unsigned cursor=0;
	while(irq_stat_next(&cursor,&stat))
		if(stat.irq==irq)return true;
	return false;
}

static void nvmem_offset(uint32_t offset){
	put_le32(nvmem.data,offset);
}

static uint32_t nvmem_offset_value(void){
	return get_le32(nvmem.data);
}

static int test_carry(void){
	const driver*drv=driver_find_by_id("qcom-pm8xxx-rtc");
	device*dev=NULL;
	rtc_carry state={0};
	timespec time={0};
	bool started=false;
	int node,r=EIO;
	if(!drv||(node=of_path_offset(tree,"/spmi@0/pmic@0/rtc-carry"))<0)goto out;
	if(fill8(RTC_CTRL,0x80)||fill32(RTC_READ,0x1000))goto out;
	qcom_pmic_fixture_clear_events(fixture);
	if(!(dev=new_dev(node,drv,"rtc-carry"))||drv->probe(dev)!=0)goto out;
	started=true;
	carry=&state,state.active=true;
	state.pending=false;
	state.reads4=state.reads1=0;
	if(pm8xxx_ops.read_time(dev,&time)!=0)goto out;
	state.active=false;
	check(state.reads4==1&&state.reads1==1,
		"read the RTC counter once when no carry is pending");
	check(drop_dev(dev,drv,true)==0,"remove the RTC without an alarm");
	dev=NULL,started=false;

	if(fill32(RTC_READ,0x1000))goto out;
	if(!(dev=new_dev(node,drv,"rtc-carry")))goto out;
	carry=&state,state.active=true;
	state.pending=true;
	state.reads4=state.reads1=0;
	if(drv->probe(dev)!=0)goto out;
	started=true;
	state.active=false;
	check(state.reads4==2&&state.reads1==1,
		"re-read the counter when the low byte carries");
	state.pending=false;
	state.active=true;
	state.reads4=state.reads1=0;
	if(pm8xxx_ops.read_time(dev,&time)!=0)goto out;
	state.active=false;
	check(near_seconds(0x10000,time.tv_sec),
		"use the re-read counter across the 32-bit boundary");
	check(drop_dev(dev,drv,true)==0,"remove the carry-test RTC");
	dev=NULL,started=false;
	r=0;
out:
	carry=NULL;
	if(dev)drop_dev(dev,drv,started);
	return r;
}

static int test_pm8941(void){
	const driver*drv=driver_find_by_id("qcom-pm8xxx-rtc");
	device*dev=NULL;
	timespec time={0};
	rtc_alarm alarm={0},readback={0};
	irq_type type;
	unsigned irq=0;
	uint32_t value;
	uint64_t events;
	uint8_t ctrl,alarm_ctrl;
	size_t sources=wake_source_count();
	bool started=false;
	int node,r=EIO;
	if(!drv||(node=of_path_offset(tree,"/spmi@0/pmic@0/rtc-main"))<0)goto out;
	if(fill8(RTC_CTRL,0)||fill8(ALARM_CTRL,0x80)||fill8(ALARM_STS,1)||
		fill32(RTC_READ,1000)||fill32(ALARM_RW,2000))goto out;
	qcom_pmic_fixture_clear_events(fixture);
	if(!(dev=new_dev(node,drv,"rtc-main")))goto out;
	rtc_test_irq_type=IRQ_TYPE_NONE;
	check(drv->probe(dev)==0,"probe a PM8941 RTC with an alarm");
	started=true;
	check(rtc_test_irq_type==IRQ_TYPE_EDGE_RISING,
		"program an unspecified alarm IRQ as rising edge");
	check(wake_source_count()==sources+(wake_expected()?1:0),
		"register a usable alarm as a wake source without wakeup-source");
	check(writes_at(ALARM_CTRL)==0,
		"leave the mainline alarm control untouched during probe");
	check(!read(RTC_CTRL,&ctrl,1)&&(ctrl&0x80),
		"enable a stopped RTC counter during probe");
	check(pm8xxx_ops.read_time(dev,&time)==0&&near_seconds(1000,time.tv_sec),
		"read the wall clock from the RTC counter");
	check(pm8xxx_ops.read_alarm(dev,&readback)==0&&
		readback.time.tv_sec==2000&&
		readback.enabled,"read the enabled alarm time");
	alarm=(rtc_alarm){.time={.tv_sec=3000},.enabled=true};
	qcom_pmic_fixture_clear_events(fixture);
	check(pm8xxx_ops.set_alarm(dev,&alarm)==0,
		"program an alarm through the PM8941 register layout");
	check(saw_event(QCOM_PMIC_FIXTURE_WRITE,ALARM_RW)&&
		!read32(ALARM_RW,&value)&&value==3000,
		"write the alarm counter in little-endian order");
	check(pm8xxx_ops.read_alarm(dev,&readback)==0&&
		readback.time.tv_sec==3000&&
		readback.enabled,"read back the programmed alarm");
	check(pm8xxx_ops.alarm_enable(dev,false)==0,
		"disable the alarm through the RTC interface");
	check(!read32(ALARM_RW,&value)&&value==0&&
		pm8xxx_ops.read_alarm(dev,&readback)==0&&!readback.enabled,
		"clear the alarm counter when it is disabled");
	alarm=(rtc_alarm){.time={.tv_sec=1234},.enabled=true};
	if(pm8xxx_ops.set_alarm(dev,&alarm)||fill8(ALARM_STS,1))goto out;
	check(of_irq_get(&dev->of,0,&irq,&type)==0,
		"resolve the RTC alarm IRQ");
	events=rtc_alarm_events();
	check(irq&&irq_dispatch_domain(root,0x51,0),
		"dispatch the RTC alarm IRQ");
	check(!read(ALARM_CTRL,&alarm_ctrl,1)&&!(alarm_ctrl&0x80)&&
		!read(ALARM_STS,&ctrl,1)&&ctrl==0,
		"mask the alarm and clear its status in the IRQ handler");
	if(host_rtc_detached)check(rtc_alarm_events()==events+1,
		"notify the RTC core once for the alarm");
	{
		const uint64_t generation_a=0x504d384100000001ULL;
		const uint64_t generation_b=0x504d384100000002ULL;
		rtc_alarm first={.time={.tv_sec=3200},.enabled=true};
		rtc_alarm second={.time={.tv_sec=4000},.enabled=true};
		rtc_alarm off={.enabled=false};
		pm8xxx_alarm_race race={0};
		timespec deadline={0};
		uint64_t generation=0;
		bool have_deadline=false;
		int r;
		check(host_rtc_detached&&rtc_device_get()==dev,
			"make the fixture PMIC the core RTC");
		if(host_rtc_detached){
			check(!rtc_set_alarm_tagged(&first,generation_a,NULL),
				"arm the PM8xxx alarm race");
			r=pm8xxx_alarm_race_run(dev,&second,generation_b,&race);
			if(r)log_error("PM8xxx alarm race setup failed: %s",
				strerror(r));
			check(!r,
				"pause the PM8xxx IRQ before its core publication");
			check(rtc_test_last_alarm_event(&generation,&have_deadline,
				&deadline)&&generation==generation_a&&have_deadline&&
				deadline.tv_sec==first.time.tv_sec,
				"PM8xxx keeps the fired generation across a concurrent rearm");
			check(!rtc_set_alarm_tagged(&off,0,NULL),
				"disarm the PM8xxx alarm race");
		}
	}
	if(fill8(ALARM_CTRL,0x80)||fill8(RTC_CTRL,0x80))goto out;
	qcom_pmic_fixture_clear_events(fixture);
	time=(timespec){.tv_sec=0x12345678};
	check(pm8xxx_ops.set_time(dev,&time)==0,
		"write an allow-set-time RTC");
	check(write_sequence(RTC_WRITE),
		"write zero, bytes 1-3 and byte 0 in the hardware order");
	check(!read32(RTC_WRITE,&value)&&value==0x12345678,
		"store the new counter in the RTC registers");
	check(!read(RTC_CTRL,&ctrl,1)&&(ctrl&0x80)&&
		!read(ALARM_CTRL,&alarm_ctrl,1)&&(alarm_ctrl&0x80),
		"re-enable the counter and restore the alarm after a write");
	time=(timespec){.tv_sec=UINT32_MAX};
	check(pm8xxx_ops.set_time(dev,&time)==0&&
		!read32(RTC_WRITE,&value)&&
		value==UINT32_MAX,"write the 32-bit counter boundary");
	r=pm8xxx_ops.read_time(dev,&time);
	check(r==0&&near_seconds(UINT32_MAX,time.tv_sec),
		"read the 32-bit counter boundary without truncation");
	alarm=(rtc_alarm){.time={.tv_sec=UINT32_MAX},.enabled=true};
	check(pm8xxx_ops.set_alarm(dev,&alarm)==0&&
		pm8xxx_ops.read_alarm(dev,&readback)==0&&
		readback.time.tv_sec==UINT32_MAX,
		"program and read the 32-bit alarm boundary");
	alarm.time.tv_sec=(time_t)UINT32_MAX+1;
	check(pm8xxx_ops.set_alarm(dev,&alarm)==EINVAL,
		"reject an alarm beyond the 32-bit counter");
	alarm.time.tv_sec=-1;
	check(pm8xxx_ops.set_alarm(dev,&alarm)==EINVAL,
		"reject a negative alarm time");
	time=(timespec){.tv_sec=(time_t)UINT32_MAX+1};
	check(pm8xxx_ops.set_time(dev,&time)==EINVAL,
		"reject a time beyond the 32-bit counter");
	time=(timespec){.tv_sec=-1};
	check(pm8xxx_ops.set_time(dev,&time)==EINVAL,
		"reject a negative time");
	time=(timespec){.tv_sec=1,.tv_nsec=1000000000L};
	check(pm8xxx_ops.set_time(dev,&time)==EINVAL,
		"reject an out-of-range nanosecond field");
	r=0;
out:
	if(dev)check(drop_dev(dev,drv,started)==0,"remove the PM8941 RTC");
	if(started){
		check(!irq||!irq_has_action(irq),"release the alarm IRQ on remove");
		if(host_rtc_detached)check(rtc_read_time(&time)==ENODEV,
			"unregister the PMIC RTC on remove");
	}
	return r;
}

typedef struct wake_layout{
	const char*path;
	uint32_t hwirq;
	uint16_t ctrl,read,alarm_rw,alarm_ctrl,alarm_sts,other_alarm;
}wake_layout;

static unsigned armed_count(void){
	return __atomic_load_n(&wake_armed_count,__ATOMIC_ACQUIRE);
}

static uint64_t rtc_wake_events(void){
	suspend_status status;
	suspend_get_status(&status);
	return status.rtc_events;
}

static int wake_case(const wake_layout*layout){
	const driver*drv=driver_find_by_id("qcom-pm8xxx-rtc");
	device*dev=NULL;
	timespec time={0};
	rtc_alarm alarm={.time={.tv_sec=3000},.enabled=true};
	suspend_status status;
	size_t sources=wake_source_count();
	unsigned armed=armed_count(),irqs=wake_irq_count;
	uint64_t events,active;
	uint32_t value;
	uint8_t ctrl;
	bool started=false,expect;
	int node,r=EIO;
	if(!drv||(node=fdt_path_offset(tree,layout->path))<0)goto out;
	if(fill8(layout->ctrl,0x80)||fill8(layout->alarm_ctrl,0)||
		fill8(layout->alarm_sts,0)||fill32(layout->read,1000)||
		fill32(layout->alarm_rw,0)||fill32(layout->other_alarm,0))goto out;
	if(!(dev=new_dev(node,drv,layout->path)))goto out;
	check(drv->probe(dev)==0,"probe an alarm-capable PMIC RTC");
	started=true;
	expect=wake_expected();
	check(wake_source_count()==sources+(expect?1:0),
		"register one wake source only when s2idle can use it");
	check(pm8xxx_ops.read_time(dev,&time)==0&&near_seconds(1000,time.tv_sec),
		"read the counter through the match-data layout");
	qcom_pmic_fixture_clear_events(fixture);
	check(pm8xxx_ops.set_alarm(dev,&alarm)==0&&
		!read32(layout->alarm_rw,&value)&&value==3000&&
		!read(layout->alarm_ctrl,&ctrl,1)&&(ctrl&0x80)&&
		writes_at(layout->other_alarm)==0,
		"program the alarm through the match-data layout");
	if(!expect){
		r=0;
		goto out;
	}
	wake_checked=true;
	suspend_get_status(&status);
	check(status.supported&&wake_irq_count==irqs+1,
		"offer s2idle once the alarm wake IRQ is live");
	check(armed_count()==armed+1,"arm the wake source with the alarm");
	if(fill8(layout->alarm_sts,1))goto out;
	events=rtc_wake_events();
	active=wake_active_count();
	check(irq_dispatch_domain(root,layout->hwirq,0),
		"dispatch the wake alarm IRQ");
	check(!read(layout->alarm_ctrl,&ctrl,1)&&!(ctrl&0x80)&&
		!read(layout->alarm_sts,&ctrl,1)&&ctrl==0,
		"mask the alarm and clear its status before waking");
	check(rtc_wake_events()==events+1&&armed_count()==armed,
		"signal the wake once and disarm the source");
	check(irq_dispatch_domain(root,layout->hwirq,0)&&
		rtc_wake_events()==events+1,
		"ignore a repeated alarm IRQ until the alarm is re-armed");
	rtc_ipcbus_test_flush_alarm();
	check(wake_active_count()==active,
		"release the wake hold once the alarm is published");
	check(pm8xxx_ops.set_alarm(dev,&alarm)==0&&armed_count()==armed+1&&
		pm8xxx_ops.alarm_enable(dev,false)==0&&armed_count()==armed,
		"disarm the wake source with the alarm");
	alarm.enabled=false;
	check(pm8xxx_ops.set_alarm(dev,&alarm)==0&&armed_count()==armed,
		"keep the wake source unarmed for a disabled alarm");
	check(pm8xxx_ops.alarm_enable(dev,true)==0&&armed_count()==armed+1,
		"re-arm the wake source with the alarm");
	r=drop_dev(dev,drv,true);
	dev=NULL,started=false;
	check(!r&&wake_source_count()==sources&&wake_irq_count==irqs&&
		armed_count()==armed,"withdraw the wake source on remove");
out:
	if(dev)drop_dev(dev,drv,started);
	return r;
}

static int test_wake(void){
	static const wake_layout layouts[]={
		{"/spmi@0/pmic@0/rtc-wake",0x57,RTC_CTRL,RTC_READ,
			ALARM_RW,ALARM_CTRL,ALARM_STS,0x6240},
		{"/spmi@0/pmic@0/rtc-wake-k",0x58,0x6146,0x6148,
			0x6240,0x6246,0x6248,ALARM_RW},
	};
	int r;
	for(size_t i=0;i<ARRAY_SIZE(layouts);i++)
		if((r=wake_case(&layouts[i]))!=0)return r;
	return 0;
}

/* reboot_timeout= keeps wake IRQs deferred; cancelling applies them once. */
static int test_deadline(void){
	const driver*drv=driver_find_by_id("qcom-pm8xxx-rtc");
	device*dev=NULL;
	rtc_alarm alarm={.time={.tv_sec=3000},.enabled=true};
	suspend_status status;
	size_t sources=wake_source_count();
	unsigned armed=armed_count(),irqs=wake_irq_count;
	unsigned until=(unsigned)(timer_read_milliseconds()/1000U)+86400U;
	uint64_t events;
	bool started=false,deadline=false;
	int node,r=EIO;
	if(!wake_expected()||kern_reboot_timeout_remaining_ms()){
		log_info("skip the boot deadline wake test");
		return 0;
	}
	if(!drv||(node=fdt_path_offset(tree,"/spmi@0/pmic@0/rtc-wake"))<0)goto out;
	if(fill8(RTC_CTRL,0x80)||fill8(ALARM_CTRL,0x80)||fill8(ALARM_STS,0)||
		fill32(RTC_READ,1000)||fill32(ALARM_RW,3000))goto out;
	if(kern_reboot_timeout_test_arm(until))goto out;
	deadline=true;
	if(!(dev=new_dev(node,drv,"rtc-deadline")))goto out;
	check(drv->probe(dev)==0,"probe an alarm RTC under a boot deadline");
	started=true;
	deadline_checked=true;
	suspend_get_status(&status);
	check(wake_source_count()==sources+1&&wake_irq_count==irqs&&
		armed_count()==armed&&!status.supported,
		"defer the wake IRQ while the boot deadline is armed");
	check(!kern_reboot_timeout_cancel(),"cancel the boot deadline");
	deadline=false;
	suspend_get_status(&status);
	check(wake_source_count()==sources+1&&wake_irq_count==irqs+1&&
		armed_count()==armed+1&&status.supported,
		"apply the deferred wake IRQ and its alarm on cancel");
	check(kern_reboot_timeout_cancel()==ENOENT&&wake_source_count()==sources+1&&
		wake_irq_count==irqs+1&&armed_count()==armed+1,
		"reject a second cancel without touching the wake IRQ");
	wake_irq_reevaluate();
	wake_irq_reevaluate();
	suspend_get_status(&status);
	check(wake_source_count()==sources+1&&wake_irq_count==irqs+1&&
		armed_count()==armed+1&&status.supported,
		"apply the deferred wake IRQ exactly once on re-evaluation");
	check(!kern_reboot_timeout_test_arm(until),"arm the boot deadline again");
	deadline=true;
	suspend_get_status(&status);
	check(wake_source_count()==sources+1&&wake_irq_count==irqs&&
		armed_count()==armed&&!status.supported,
		"withdraw but keep the wake IRQ when the deadline returns");
	if(fill8(ALARM_STS,1))goto out;
	events=rtc_wake_events();
	check(irq_dispatch_domain(root,0x57,0)&&rtc_wake_events()==events,
		"consume an alarm without a wake while the deadline is armed");
	rtc_ipcbus_test_flush_alarm();
	check(!kern_reboot_timeout_cancel(),"cancel the boot deadline again");
	deadline=false;
	check(wake_irq_count==irqs+1&&armed_count()==armed,
		"restore the wake IRQ without re-arming a consumed alarm");
	wake_irq_reevaluate();
	check(wake_source_count()==sources+1&&wake_irq_count==irqs+1&&
		armed_count()==armed,
		"keep a restored, consumed wake IRQ stable on re-evaluation");
	check(pm8xxx_ops.set_alarm(dev,&alarm)==0&&armed_count()==armed+1,
		"arm the restored wake IRQ with a new alarm");
	r=drop_dev(dev,drv,true);
	dev=NULL,started=false;
	check(!r&&wake_source_count()==sources&&wake_irq_count==irqs&&
		armed_count()==armed,"withdraw the restored wake source on remove");
out:
	if(dev)drop_dev(dev,drv,started);
	if(deadline)(void)kern_reboot_timeout_cancel();
	return r;
}

static int test_no_alarm(void){
	const driver*drv=driver_find_by_id("qcom-pm8xxx-rtc");
	device*dev=NULL;
	rtc_alarm alarm={.time={.tv_sec=1},.enabled=true};
	timespec time={0};
	bool started=false;
	size_t sources=wake_source_count();
	int node,r=EIO;
	if(!drv||(node=of_path_offset(tree,"/spmi@0/pmic@0/rtc-no-alarm"))<0)goto out;
	if(fill8(ALARM_CTRL,0x80)||fill32(ALARM_RW,1000))goto out;
	if(!(dev=new_dev(node,drv,"rtc-no-alarm")))goto out;
	check(drv->probe(dev)==0,"probe a PMK8350 RTC without an alarm");
	started=true;
	check(wake_source_count()==sources,"register no wake source for qcom,no-alarm");
	check(pm8xxx_ops.read_alarm(dev,&alarm)==ENOTSUP&&
		pm8xxx_ops.set_alarm(dev,&alarm)==ENOTSUP&&
		pm8xxx_ops.alarm_enable(dev,true)==ENOTSUP,
		"reject alarm operations for qcom,no-alarm");
	check(pm8xxx_ops.read_time(dev,&time)==0,
		"keep reading the clock without alarm support");
	r=0;
out:
	if(dev)drop_dev(dev,drv,started);
	return r;
}

static int test_nvmem_bad(void){
	const driver*drv=driver_find_by_id("qcom-pm8xxx-rtc");
	device*dev=NULL;
	int node,r=EIO;
	if(!drv||(node=of_path_offset(tree,"/spmi@0/pmic@0/rtc-offset-bad"))<0)goto out;
	if(!(dev=new_dev(node,drv,"rtc-offset-bad")))goto out;
	check(drv->probe(dev)==EINVAL,
		"reject an nvmem offset cell that is not four bytes");
	check(eeprom.users==0,"release the rejected nvmem offset cell");
	r=0;
out:
	drop_dev(dev,drv,false);
	return r;
}

static int test_uefi(void){
	const driver*drv=driver_find_by_id("qcom-pm8xxx-rtc");
	device*dev=NULL;
	int node,r=EIO;
	if(!drv||(node=of_path_offset(tree,"/spmi@0/pmic@0/rtc-uefi"))<0)goto out;
	if(!(dev=new_dev(node,drv,"rtc-uefi")))goto out;
	if(efi_rt.rt){
		log_debug("skip UEFI deferral test with active runtime services");
	}else{
		check(drv->probe(dev)==EPROBE_DEFER,
			"defer a UEFI offset RTC without runtime services");
	}
	r=0;
out:
	drop_dev(dev,drv,false);
	return r;
}

static int test_nvmem(void){
	const driver*drv=driver_find_by_id("qcom-pm8xxx-rtc");
	device*dev=NULL;
	timespec time={0};
	rtc_alarm alarm={0},readback={0};
	irq_type type;
	unsigned irq=0;
	uint32_t value;
	bool started=false;
	int node,r=EIO;
	if(!drv||(node=of_path_offset(tree,"/spmi@0/pmic@0/rtc-offset"))<0)goto out;
	if(fill8(RTC_CTRL,0x80)||fill8(ALARM_CTRL,0x80)||fill8(ALARM_STS,1)||
		fill32(RTC_READ,1000)||fill32(ALARM_RW,2000))goto out;
	nvmem_offset(500),nvmem.reads=nvmem.writes=0;
	if(!(dev=new_dev(node,drv,"rtc-offset")))goto out;
	rtc_test_irq_type=IRQ_TYPE_NONE;
	check(drv->probe(dev)==0,"probe an RTC with an nvmem offset");
	started=true;
	check(rtc_test_irq_type==IRQ_TYPE_LEVEL_HIGH,
		"preserve the alarm IRQ trigger from the device tree");
	check(nvmem.reads&&nvmem_offset_value()==500,
		"load the offset from the four-byte nvmem cell");
	check(pm8xxx_ops.read_time(dev,&time)==0&&
		near_seconds(1500,time.tv_sec),
		"add the nvmem offset to the raw counter");
	check(pm8xxx_ops.read_alarm(dev,&readback)==0&&
		readback.time.tv_sec==2500,
		"add the nvmem offset to the alarm time");
	alarm=(rtc_alarm){.time={.tv_sec=2600},.enabled=true};
	check(pm8xxx_ops.set_alarm(dev,&alarm)==0&&
		!read32(ALARM_RW,&value)&&value==2100,
		"subtract the nvmem offset before writing an alarm");
	check(of_irq_get(&dev->of,0,&irq,&type)==0,
		"resolve the offset RTC alarm IRQ");
	check(kern_reboot_notify_register(
		REBOOT_PRIO_PRE,pm8xxx_rtc_reboot_notify,dev->data)==EEXIST,
		"register one pre-reboot offset notifier");
	time=(timespec){.tv_sec=1510};
	check(pm8xxx_ops.set_time(dev,&time)==0&&nvmem.writes==0,
		"defer an offset change below thirty seconds");
	pm8xxx_rtc_reboot_notify(&(kern_reboot_notify_data){
		.mode=REBOOT_REBOOT_COLD,.data=dev->data,
	});
	check(nvmem.writes==1&&nvmem_offset_value()==510,
		"flush a deferred offset from the reboot notifier");
	time=(timespec){.tv_sec=1540};
	check(pm8xxx_ops.set_time(dev,&time)==0&&nvmem.writes==2&&
		nvmem_offset_value()==540,
		"store an offset change of at least thirty seconds");
	pm8xxx_rtc_reboot_notify(&(kern_reboot_notify_data){
		.mode=REBOOT_REBOOT_COLD,.data=dev->data,
	});
	check(nvmem.writes==2,"skip the notifier flush for a clean offset");
	time=(timespec){.tv_sec=1545};
	check(pm8xxx_ops.set_time(dev,&time)==0&&nvmem.writes==2,
		"defer the final small offset update");
	check(drv->remove(dev)==0,"remove the nvmem-backed RTC");
	started=false;
	check(nvmem.writes==2&&nvmem_offset_value()==540,
		"leave a deferred offset unwritten on remove");
	check(kern_reboot_notify_unregister(
		REBOOT_PRIO_PRE,pm8xxx_rtc_reboot_notify,dev->data)==ENOENT,
		"unregister the offset notifier on remove");
	check(!irq||!irq_has_action(irq),"release the offset RTC alarm IRQ");
	check(eeprom.users==0,"release the nvmem offset cell on remove");
	r=0;
out:
	if(dev)drop_dev(dev,drv,started);
	return r;
}

static int test_qpnp(void){
	const driver*drv=driver_find_by_id("qcom-pm8xxx-rtc");
	device*dev=NULL,*ro=NULL,*bad=NULL;
	timespec time={0};
	rtc_alarm alarm={0};
	of_node alarm_node;
	irq_type type;
	unsigned irq=0;
	uint32_t value;
	uint64_t events;
	uint8_t ctrl,status;
	size_t sources=wake_source_count();
	bool started=false,ro_started=false;
	int node,alarm_path,r=EIO;
	if(!drv||(node=of_path_offset(tree,"/spmi@0/pmic@0/qpnp-rtc@6000"))<0)
		goto out;
	if(fill8(0x6005,1)||fill8(0x6105,3)||fill8(RTC_CTRL,0x80)||
		fill8(ALARM_CTRL,0x80)||fill32(RTC_READ,1000)||
		fill32(ALARM_RW,2000))goto out;
	if(!(dev=new_dev(node,drv,"qpnp-rtc")))goto out;
	qcom_pmic_fixture_clear_events(fixture);
	rtc_test_irq_type=IRQ_TYPE_NONE;
	check(drv->probe(dev)==0,
		"probe qpnp child resources by their RTC and alarm subtypes");
	started=true;
	check(rtc_test_irq_type==IRQ_TYPE_EDGE_RISING,
		"program an unspecified qpnp alarm IRQ as rising edge");
	check(writes_at(ALARM_CTRL)==1,
		"issue the single downstream probe alarm-abort write");
	check(wake_source_count()==sources+
		(wake_expected()?1:0),
		"register the qpnp alarm child as a wake source");
	check(!read(RTC_CTRL,&ctrl,1)&&(ctrl&0x80),
		"require an enabled qpnp RTC counter");
	check(!read(ALARM_CTRL,&ctrl,1)&&(ctrl&1),
		"abort a stale qpnp alarm during probe");
	if(fill8(ALARM_CTRL,0x80)||fill8(RTC_CTRL,0x80))goto out;
	qcom_pmic_fixture_clear_events(fixture);
	time=(timespec){.tv_sec=0x12345678};
	check(pm8xxx_ops.set_time(dev,&time)==0,
		"honor qcom,qpnp-rtc-write for a child-bound RTC");
	check(write_sequence(RTC_WRITE)&&
		!read32(RTC_WRITE,&value)&&value==0x12345678,
		"write the qpnp counter in the hardware order");
	check(!read(RTC_CTRL,&ctrl,1)&&(ctrl&0x80),
		"keep the qpnp RTC enabled after a time write");
	alarm=(rtc_alarm){.time={.tv_sec=3000},.enabled=true};
	check(pm8xxx_ops.set_alarm(dev,&alarm)==0&&
		!read32(ALARM_RW,&value)&&
		value==3000,"program a qpnp alarm through the alarm child");
	alarm_path=of_path_offset(
		tree,"/spmi@0/pmic@0/qpnp-rtc@6000/alarm@6100"
	);
	alarm_node=(of_node){.fdt=&tree,.node=alarm_path};
	check(alarm_path>=0&&of_irq_get(&alarm_node,0,&irq,&type)==0,
		"resolve the qpnp alarm child IRQ");
	if(fill8(ALARM_STS,0))goto out;
	events=rtc_alarm_events();
	check(irq&&irq_dispatch_domain(root,0x53,0),
		"dispatch the qpnp alarm child IRQ");
	check(!read(ALARM_CTRL,&ctrl,1)&&!(ctrl&0x80)&&
		!read(ALARM_STS,&status,1)&&status==1,
		"write one to clear the qpnp alarm status");
	if(host_rtc_detached)check(rtc_alarm_events()==events+1,
		"notify the RTC core for the qpnp alarm");
	check(drv->remove(dev)==0&&wake_source_count()==sources,
		"remove the writable qpnp RTC and its wake source");
	started=false;
	check(!irq||!irq_has_action(irq),"release the qpnp alarm IRQ");
	if(host_rtc_detached)check(rtc_read_time(&time)==ENODEV,
		"unregister the qpnp RTC on remove");
	drop_dev(dev,drv,false),dev=NULL;

	if(fill8(0x8005,1)||fill8(0x8105,3)||fill8(0x8046,0x80)||
		fill8(0x8146,0x80)||fill32(0x8048,1000))goto out;
	if((node=of_path_offset(tree,"/spmi@0/pmic@0/qpnp-rtc-ro@8000"))<0||
		!(ro=new_dev(node,drv,"qpnp-rtc-ro")))goto out;
	check(drv->probe(ro)==0,
		"probe a qpnp RTC without the write permission");
	ro_started=true;
	time=(timespec){.tv_sec=2000};
	check(pm8xxx_ops.set_time(ro,&time)==ENODEV,
		"refuse to set time without qcom,qpnp-rtc-write or an offset");

	if(fill8(0x7005,8))goto out;
	if((node=of_path_offset(tree,"/spmi@0/pmic@0/qpnp-rtc-bad@7000"))<0||
		!(bad=new_dev(node,drv,"qpnp-rtc-bad")))goto out;
	check(drv->probe(bad)==EINVAL,
		"reject an unknown qpnp child subtype");
	r=0;
out:
	if(dev)drop_dev(dev,drv,started);
	if(started){
		check(!read(ALARM_CTRL,&ctrl,1)&&!(ctrl&0x80),
			"leave the qpnp alarm masked after the IRQ");
		check(!irq||!irq_has_action(irq),"release the qpnp alarm IRQ");
	}
	if(ro)drop_dev(ro,drv,ro_started);
	drop_dev(bad,drv,false);
	return r;
}

static int observer_case(const driver*drv,int node,uint32_t raw,uint32_t expected,bool runtime){
	device*dev=new_dev(node,drv,"rtc-observer");
	timespec t={0};
	rtc_info info={0};
	if(!dev)return ENOMEM;
	rtc_test_irq_type=IRQ_TYPE_NONE;
	if(fill8(0x6146,0x80)||fill32(0x6148,raw)){
		drop_dev(dev,drv,false);
		return EIO;
	}
	unsigned writes=observer_writes;
	size_t sources=wake_source_count();
	int r=drv->probe(dev);
	if(r){
		log_error("observer probe failed: %d",r);
		drop_dev(dev,drv,false);
		return r;
	}
	check(rtc_device_get()==dev&&!rtc_info_get(&info)&&info.present&&
		info.can_set_time&&!info.can_read_alarm&&!info.can_set_alarm&&
		!info.can_toggle_alarm,"registered observer exposes time only");
	check(rtc_test_irq_type==IRQ_TYPE_NONE,"observer does not claim an alarm IRQ");
	check(wake_source_count()==sources,"register no wake source without an owned alarm page");
	if(expected)check(!rtc_read_time(&t)&&near_seconds(expected,t.tv_sec),"observer UTC time");
	else check(rtc_read_time(&t)==ENODATA,"uncalibrated observer rejects raw time");
	if(runtime){
		t=(timespec){.tv_sec=1700000000};
		check(!rtc_set_time(&t)&&!rtc_read_time(&t)&&near_seconds(1700000000,t.tv_sec),
			"volatile clock calibration through registered interface");
		check(!fill32(0x6148,raw-1)&&rtc_read_time(&t)==ENODATA,"reject observed rollback");
		check(!fill32(0x6148,raw)&&rtc_read_time(&t)==ENODATA,"rollback invalidates calibration");
		t=(timespec){.tv_sec=UINT32_MAX-2};
		check(!rtc_set_time(&t)&&!fill32(0x6148,raw+3)&&rtc_read_time(&t)==ENODATA,
			"reject observed UTC overflow");
	}
	check(writes==observer_writes,"observer issues no hardware writes");
	return drop_dev(dev,drv,true);
}

static int observer_alarm_case(const driver*drv,int node){
	device*dev=new_dev(node,drv,"rtc-observer-alarm");
	rtc_alarm alarm={.time={.tv_sec=1700000100},.enabled=true},readback={0};
	timespec t={0};
	rtc_info info={0};
	irq_type type;
	unsigned irq=0;
	uint32_t value;
	uint8_t ctrl,status;
	size_t sources=0;
	bool started=false;
	int r=EIO;
	if(!dev)return ENOMEM;
	if(fill8(0x6146,0x80)||fill32(0x6148,1000)||fill8(0x6246,0)||
		fill8(0x6248,0)||fill32(0x6240,0))goto out;
	observer_alarm_owned=true;
	rtc_test_irq_type=IRQ_TYPE_NONE;
	counter_page_writes=0;
	qcom_pmic_fixture_clear_events(fixture);
	sources=wake_source_count();
	if((r=drv->probe(dev))!=0){
		log_error("observer alarm probe failed: %d",r);
		goto out;
	}
	started=true;
	check(!counter_page_writes&&writes_at(0x6246)==0,
		"probe a secure counter without writing the RTC pages");
	check(rtc_test_irq_type==IRQ_TYPE_EDGE_RISING,
		"claim the alarm IRQ when this EE owns the alarm page");
	check(wake_source_count()==sources+(wake_expected()?1:0),
		"register the owned alarm page as a wake source");
	if(host_rtc_detached)check(!rtc_info_get(&info)&&info.can_read_alarm&&
		info.can_set_alarm&&info.can_toggle_alarm,
		"expose the owned alarm of an observed counter");
	check(pm8xxx_ops.set_alarm(dev,&alarm)==ENODATA&&
		pm8xxx_ops.read_alarm(dev,&readback)==ENODATA,
		"refuse alarms until the observed counter is calibrated");
	t=(timespec){.tv_sec=1700000000};
	check(!pm8xxx_ops.set_time(dev,&t),"calibrate the observed counter");
	check(!pm8xxx_ops.set_alarm(dev,&alarm)&&!read32(0x6240,&value)&&
		value==1100&&!read(0x6246,&ctrl,1)&&(ctrl&0x80),
		"program the owned alarm page in counter units");
	check(!pm8xxx_ops.read_alarm(dev,&readback)&&
		readback.time.tv_sec==1700000100&&readback.enabled,
		"read the owned alarm back in UTC");
	if(fill8(0x6248,1))goto out;
	check(of_irq_get(&dev->of,0,&irq,&type)==0&&
		irq_dispatch_domain(root,0x56,0),
		"dispatch the observed RTC alarm IRQ");
	check(!read(0x6246,&ctrl,1)&&!(ctrl&0x80)&&
		!read(0x6248,&status,1)&&status==0,
		"mask and clear the alarm through the alarm page");
	check(!counter_page_writes,"never write the secure counter page");
	r=drop_dev(dev,drv,true);
	dev=NULL,started=false;
	check(!irq||!irq_has_action(irq),"release the observed RTC alarm IRQ");
	if(r||!(dev=new_dev(node,drv,"rtc-observer-noirq")))goto out;
	rtc_test_type_error=EPERM;
	r=drv->probe(dev);
	rtc_test_type_error=0;
	check(!r,"keep an observed counter when its alarm IRQ is not ours");
	if(r){
		r=0;
		goto out;
	}
	started=true;
	if(host_rtc_detached)check(!rtc_info_get(&info)&&info.present&&
		!info.can_set_alarm,"drop the alarm without its IRQ");
	check(!irq_has_action(irq),"leave a foreign alarm IRQ unclaimed");
	check(wake_source_count()==sources,"register no wake source for a foreign alarm IRQ");
	r=drop_dev(dev,drv,true);
	dev=NULL,started=false;
out:
	observer_alarm_owned=false;
	rtc_test_type_error=0;
	if(dev)drop_dev(dev,drv,started);
	return r;
}

static int test_observer(void){
	const driver*drv=driver_find_by_id("qcom-pm8xxx-rtc");
	int node=fdt_path_offset(tree,"/spmi@0/pmic@0/rtc-observer");
	size_t len=cmdline_get_length();
	char*saved=malloc(len+1);
	if(!saved)return ENOMEM;
	cmdline_copy(saved,len+1);
	observer_fixture=true;
	cmdline_set("rtc-observer-test",0);
	int r=EIO;
	if(!drv||node<0)goto out;
	if(observer_alarm_case(drv,node))goto out;
	if(observer_case(drv,node,1000,0,true))goto out;
	static const struct {uint32_t count,utc,raw,want;int bytes;} cases[]={
		{999,1700000000,1000,1700000001,8},{990,1000,1000,1010,8},
		{1,1700000000,1000,0,0},{1,1700000000,1000,0,4},
		{1,1700000000,1000,0,16},{1001,1700000000,1000,0,8},
		{400000000,399999999,400000001,0,8},{0,UINT32_MAX,1,0,8}
	};
	cmdline_set("pm8xxx.rtc_reference=999,1700000100",0);
	for(unsigned i=0;i<ARRAY_SIZE(cases);i++){
		fdt32_t pair[4]={cpu_to_fdt32(cases[i].count),cpu_to_fdt32(cases[i].utc)};
		if(fdt_setprop(tree,node,"auxos,rtc-reference",pair,cases[i].bytes)||
		   observer_case(drv,node,cases[i].raw,cases[i].want,false))goto out;
	}
	if(fdt_delprop(tree,node,"auxos,rtc-reference")||observer_case(drv,node,1000,1700000101,false))goto out;
	static const char*const bad[]={"","1","1,","1,2,3","1a,2","1,2x",",1",
		"00000000001,1700000000","0,4294967296","4294967296,1700000000"};
	for(unsigned i=0;i<ARRAY_SIZE(bad);i++){
		char option[96];
		snprintf(option,sizeof(option),"pm8xxx.rtc_reference=%s",bad[i]);
		cmdline_set(option,0);
		if(observer_case(drv,node,1000,0,false))goto out;
	}
	cmdline_set("pm8xxx.rtc_reference",0);
	if(observer_case(drv,node,1000,0,false))goto out;
	cmdline_set("pm8xxx.rtc_reference=999,1700000100",0);
	fdt32_t pair[2]={cpu_to_fdt32(1),cpu_to_fdt32(1700000000)};
	if(fdt_setprop(tree,node,"auxos,rtc-reference",pair,sizeof(pair))||
	   fdt_setprop(tree,node,"qcom,uefi-rtc-info",NULL,0))goto out;
	if(!efi_rt.rt){
		device*dev=new_dev(node,drv,"rtc-observer-uefi");
		if(!dev)goto out;
		int status=drv->probe(dev);
		check(status==EPROBE_DEFER,"firmware offset takes precedence over boot references");
		drop_dev(dev,drv,!status);
	}
	if(fdt_delprop(tree,node,"qcom,uefi-rtc-info")||add_offset_cell(node,CELL_PHANDLE))goto out;
	nvmem_offset(500);
	if(observer_case(drv,node,1000,1500,false))goto out;
	r=0;
out:
	observer_fixture=false;
	cmdline_set(saved,0);
	free(saved);
	return r;
}

static int qcom_pmic_rtc_test(void){
	int controller,r=EIO;
	bool eeprom_registered=false;
	if(build_tree())goto out;
	if((controller=of_path_offset(tree,"/spmi@0"))<0)goto out;
	if(!(fixture=zalloc(sizeof(*fixture))))goto out;
	if(qcom_pmic_fixture_init(fixture,tree,controller,"pmic-rtc-fixture"))
		goto out;
	fixture->controller.ops=&rtc_test_ops;
	if(qcom_pmic_fixture_register(fixture))goto out;
	if(!(root=irq_domain_create(
		"rtc-test-intc",tree,of_path_offset(tree,"/intc"),
		128,&rtc_test_chip,&rtc_test_irq_ops,NULL,NULL,0
	)))goto out;
	host_rtc=device_find_by_driver_id("arm-pl031");
	if(host_rtc&&driver_call_remove(host_rtc)==0)host_rtc_detached=true;
	if((r=test_carry()))goto out;
	if((r=test_pm8941()))goto out;
	if((r=test_no_alarm()))goto out;
	if((r=test_wake()))goto out;
	if((r=test_deadline()))goto out;
	if((r=test_qpnp()))goto out;
	if((r=test_uefi()))goto out;
	memzero(&nvmem,sizeof(nvmem));
	eeprom=(eeprom_device){
		.name="pmic-rtc-nvmem",.ops=&nvmem_ops,
		.size=sizeof(nvmem.data),.of_fdt=tree,
		.of_node=of_path_offset(tree,"/eeprom"),.of_node_valid=true,
	};
	if((r=eeprom_register_device(&eeprom))!=0)goto out;
	eeprom_registered=true;
	if((r=test_nvmem_bad()))goto out;
	if((r=test_nvmem()))goto out;
	if((r=test_observer()))goto out;
	r=failed?EIO:0;
out:
	if(eeprom_registered&&eeprom_unregister_device(&eeprom)!=0){
		check(false,"release the nvmem provider after the RTC tests");
		r=EIO;
	}
	if(fixture&&fixture->registered)qcom_pmic_fixture_unregister(fixture);
	free(fixture),fixture=NULL;
	if(root)irq_domain_remove(root),root=NULL;
	if(host_rtc_detached){
		check(driver_call_probe(host_rtc)==0,"restore the host RTC");
		host_rtc_detached=false;
	}
	free(tree),tree=NULL;
	if(failed)r=EIO;
	log_info("Qualcomm PMIC RTC: %u passed, %u failed, wake %s, deadline %s",
		passed,failed,wake_checked?"checked":"skipped",
		deadline_checked?"checked":"skipped");
	return r;
}

REGISTER_DRIVER_SELFTEST(
	qcom_pmic_rtc,"qcom-pmic-rtc",
	"Qualcomm PMIC RTC time, alarm and offset",
	qcom_pmic_rtc_test,SELFTEST_DEFAULT
);
