/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-spm-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/mm/mmio.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/soc/qcom/spm/spm.h"

typedef struct spm_test{
	fdt tree;
	uint64_t storage[512];
	uint8_t regs[0x1000];
	device*dev;
	device_mem res;
	unsigned writes;
	unsigned order[16];
}spm_test;

static unsigned passed,failed;

#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)

static void test_write(void*context,void*address,uint32_t value){
	spm_test*f=context;
	if(f->writes<ARRAY_SIZE(f->order))f->order[f->writes]=(unsigned)((uint8_t*)address-f->regs);
	f->writes++;
	mmio_write32(address,value);
}

static uint32_t test_read_zero(void*context,const void*address){
	(void)context;
	(void)address;
	return 0;
}

static int probe_device(spm_test*f){
	qcom_spm*spm=f->dev->data;
	spm->write32=test_write;
	spm->io_context=f;
	return f->dev->driver->probe(f->dev);
}

static int fixture_start(spm_test*f,const char*compatible,const char*status){
	of_match*match=NULL;
	const driver*drv;
	fdt32_t reg[]={cpu_to_fdt32(0xb089000),cpu_to_fdt32(0x1000)};
	fdt32_t phandle=cpu_to_fdt32(0x10);
	int node,cpus,cpu;
	memzero(f,sizeof(*f));
	drv=driver_find_by_compatible(compatible,strlen(compatible),&match);
	if(!drv||!match||!drv->probe||!drv->remove)return ENODEV;
	if(!(f->dev=device_create_by_driver(drv)))return ENOMEM;
	strcpy(f->dev->id,"qcom-spm-test");
	f->dev->status=DEVICE_PROBING;
	f->dev->of.match=match;
	f->tree=f->storage;
	if(fdt_create_empty_tree(f->tree,sizeof(f->storage)))return EIO;
	if(fdt_setprop_u32(f->tree,0,"#address-cells",1)||
	   fdt_setprop_u32(f->tree,0,"#size-cells",1))return EIO;
	node=fdt_add_subnode(f->tree,0,"spm");
	if(node<0||fdt_setprop_string(f->tree,node,"compatible",compatible)||
	   fdt_setprop(f->tree,node,"reg",reg,sizeof(reg))||
	   fdt_setprop(f->tree,node,"phandle",&phandle,sizeof(phandle)))return EIO;
	if(status&&(fdt_setprop_string(f->tree,node,"status",status)||
	   !fdt_getprop(f->tree,node,"status",NULL)))return EIO;
	cpus=fdt_add_subnode(f->tree,0,"cpus");
	if(cpus<0)return EIO;
	cpu=fdt_add_subnode(f->tree,cpus,"cpu@0");
	if(cpu<0||fdt_setprop(f->tree,cpu,"qcom,saw",&phandle,sizeof(phandle)))return EIO;
	f->dev->of.fdt=&f->tree;
	node=fdt_path_offset(f->tree,"/spm");
	if(node<0)return EIO;
	f->dev->of.node=node;
	f->res=(device_mem){.base=(uintptr_t)f->regs,.length=sizeof(f->regs)};
	f->dev->res=&f->res;
	return 0;
}

static void fixture_finish(spm_test*f,bool probed){
	if(!f->dev)return;
	if(probed)check(!f->dev->driver->remove(f->dev));
	free(f->dev->data);
	free(f->dev);
}

static void reserved_case(const char*status){
	spm_test*f=zalloc(sizeof(*f));
	int r;
	if(!f){failed++;return;}
	if(fixture_start(f,"qcom,msm8916-saw2-v3.0-cpu",status)){
		failed++;
		goto out;
	}
	r=probe_device(f);
	check(r==ENODEV);
	check(!f->writes);
	for(unsigned i=0;i<sizeof(f->regs);i++)if(f->regs[i]){
		check(false);
		break;
	}
out:
	fixture_finish(f,false);
	free(f);
}

static void enabled_case(void){
	static const uint8_t seq[]={
		0x60,0x03,0x60,0x0b,0x0f,0x20,0x10,0x80,0x30,0x90,
		0x5b,0x60,0x03,0x60,0x3b,0x76,0x76,0x0b,0x94,0x5b,
		0x80,0x10,0x26,0x30,0x0f,
	};
	spm_test*f=zalloc(sizeof(*f));
	qcom_spm*spm;
	unsigned before;
	if(!f){failed++;return;}
	if(fixture_start(f,"qcom,msm8916-saw2-v3.0-cpu","okay")){
		failed++;
		goto out;
	}
	if(probe_device(f)){
		failed++;
		goto out;
	}
	spm=f->dev->data;
	check(f->writes==(7U+2U+1U));
	for(unsigned i=0;i<7U;i++)check(f->order[i]==0x400U+i*4U);
	check(f->order[7]==0x08U&&f->order[8]==0x34U&&f->order[9]==0x30U);
	check(!memcmp(f->regs+0x400,seq,sizeof(seq)-1U)&&
		mmio_read32(f->regs+0x418)==seq[sizeof(seq)-1U]);
	check(mmio_read32(f->regs+0x08)==0x1U);
	check(mmio_read32(f->regs+0x34)==0x3c102800U);
	check(mmio_read32(f->regs+0x30)==0x1U);
	check(!qcom_spm_set_low_power_mode(f->dev,PM_SLEEP_MODE_SPC));
	check(mmio_read32(f->regs+0x30)==0x51U&&f->order[10]==0x30U);
	check(!qcom_spm_set_low_power_mode(f->dev,PM_SLEEP_MODE_STBY));
	check(mmio_read32(f->regs+0x30)==0x1U);
	before=f->writes;
	check(qcom_spm_set_low_power_mode(f->dev,PM_SLEEP_MODE_NR)==EINVAL);
	check(f->writes==before);
	spm->read32=test_read_zero;
	before=f->writes;
	check(qcom_spm_set_mode(spm,PM_SLEEP_MODE_SPC)==ETIMEDOUT);
	check(f->writes-before==SPM_POLL_RETRIES);
	spm->read32=NULL;
	fixture_finish(f,true);
	free(f);
	return;
	out:
	fixture_finish(f,false);
	free(f);
}

static void unknown_case(void){
	of_match*match=NULL;
	const char*name="qcom,unknown-saw2";
	check(!driver_find_by_compatible(name,strlen(name),&match));
	check(!match);
}

static int qcom_spm_selftest(void){
	reserved_case("reserved");
	reserved_case("disabled");
	enabled_case();
	unknown_case();
	log_info("qcom-spm: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_spm,"qcom-spm","Qualcomm SPM/SAW ownership and sequencing",
	qcom_spm_selftest,SELFTEST_DEFAULT);
