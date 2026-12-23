/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-tsens-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/storage/eeprom.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/thermal/qcom-tsens-v2/tsens.h"

#define TSENS_TM_WORDS    128U
#define TSENS_SROT_WORDS  64U
#define TSENS_TM_SIZE     (TSENS_TM_WORDS*4U)
#define TSENS_SROT_SIZE   (TSENS_SROT_WORDS*4U)
#define TSENS_PHY_VERSION 0x20030000U
#define TSENS_IRQ_UPLOW   7U
#define TSENS_IRQ_CRIT    8U

typedef struct tsens_test{
	fdt tree;
	uint64_t storage[1024];
	uint32_t tm[TSENS_TM_WORDS];
	uint32_t srot[TSENS_SROT_WORDS];
	device_mem tm_res,srot_res;
	device*dev;
	irq_domain*domain;
	irq_chip chip;
	eeprom_device eeprom;
	uint8_t nvmem[256];
}tsens_test;

static unsigned passed,failed;

#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
#define TM_REG(f,off) (f)->tm[(off)/4U]
#define SROT_REG(f,off) (f)->srot[(off)/4U]
#define PHY_STATUS(id) (0x00a0U+(id)*4U)
#define PHY_UPLOW_THRESHOLD(id) (0x0020U+(id)*4U)
#define PHY_CONVERSION(id) (0x0060U+(id)*4U)

static int tsens_test_read(eeprom_device*eeprom,uint32_t offset,void*buffer,size_t length){
	tsens_test*f=eeprom->priv;
	if(offset>sizeof(f->nvmem)||length>sizeof(f->nvmem)-offset)return ERANGE;
	memcpy(buffer,f->nvmem+offset,length);
	return 0;
}

static void nvmem_put32(tsens_test*f,unsigned offset,uint32_t value){
	f->nvmem[offset+0]=(uint8_t)value;
	f->nvmem[offset+1]=(uint8_t)(value>>8);
	f->nvmem[offset+2]=(uint8_t)(value>>16);
	f->nvmem[offset+3]=(uint8_t)(value>>24);
}

static int fixture_tree(
	tsens_test*f,const char*compatible,int sensors,unsigned reg_mode,
	const char*const*irq_names,unsigned irq_count
){
	fdt tree;
	fdt32_t interrupts[2];
	int parent,node;
	f->tree=f->storage;
	tree=f->tree;
	if(fdt_create_empty_tree(tree,sizeof(f->storage)))return EIO;
	parent=fdt_add_subnode(tree,0,"interrupt-controller");
	if(parent<0||fdt_setprop_u32(tree,parent,"#interrupt-cells",1)||
	   fdt_setprop_u32(tree,parent,"phandle",0x100))return EIO;
	node=fdt_add_subnode(tree,0,"tsens");
	if(node<0||fdt_setprop_string(tree,node,"compatible",compatible))return EIO;
	if(sensors>=0&&fdt_setprop_u32(tree,node,"#qcom,sensors",(uint32_t)sensors))return EIO;
	if(reg_mode==1){
		if(fdt_setprop_string(tree,node,"reg-names","tm")||
		   fdt_appendprop_string(tree,node,"reg-names","srot"))return EIO;
	}else if(reg_mode==2){
		if(fdt_setprop_string(tree,node,"reg-names","srot")||
		   fdt_appendprop_string(tree,node,"reg-names","tm"))return EIO;
	}else if(reg_mode==3){
		if(fdt_setprop_string(tree,node,"reg-names","tm")||
		   fdt_appendprop_string(tree,node,"reg-names","tsens_srot_physical"))return EIO;
	}
	if(irq_count){
		if(irq_count>ARRAY_SIZE(interrupts))return EINVAL;
		for(unsigned i=0;i<irq_count;i++){
			int r=i?fdt_appendprop_string(tree,node,"interrupt-names",irq_names[i]):
				fdt_setprop_string(tree,node,"interrupt-names",irq_names[i]);
			if(r)return EIO;
			interrupts[i]=cpu_to_fdt32(TSENS_IRQ_UPLOW+i);
		}
		if(fdt_setprop(tree,node,"interrupts",interrupts,irq_count*sizeof(*interrupts))||
		   fdt_setprop_u32(tree,node,"interrupt-parent",0x100))return EIO;
	}
	f->dev->of.fdt=&f->tree;
	f->dev->of.node=node;
	return 0;
}

static void fixture_resources(tsens_test*f,unsigned reg_mode,size_t srot_length){
	f->tm_res=(device_mem){.base=(uintptr_t)f->tm,.length=TSENS_TM_SIZE};
	f->srot_res=(device_mem){.base=(uintptr_t)f->srot,.length=srot_length};
	if(reg_mode==2){
		f->srot_res.next=&f->tm_res;
		f->tm_res.next=NULL;
		f->dev->res=&f->srot_res;
	}else{
		f->tm_res.next=&f->srot_res;
		f->srot_res.next=NULL;
		f->dev->res=&f->tm_res;
	}
}

static int fixture_start(
	tsens_test*f,const char*compatible,int sensors,unsigned reg_mode,
	const char*const*irq_names,unsigned irq_count
){
	of_match*match=NULL;
	const driver*drv;
	int r;
	memzero(f,sizeof(*f));
	drv=driver_find_by_compatible(compatible,strlen(compatible),&match);
	if(!drv||!match||!drv->probe||!drv->remove)return ENODEV;
	if(!(f->dev=device_create_by_driver(drv)))return ENOMEM;
	strcpy(f->dev->id,"qcom-tsens-test");
	f->dev->status=DEVICE_PROBING;
	f->dev->of.match=match;
	if((r=fixture_tree(f,compatible,sensors,reg_mode,irq_names,irq_count))!=0)return r;
	return 0;
}

static int fixture_domain(tsens_test*f){
	int node=fdt_path_offset(f->tree,"/interrupt-controller");
	f->dev->of.node=fdt_path_offset(f->tree,"/tsens");
	if(node<0||f->dev->of.node<0)return EINVAL;
	f->chip=(irq_chip){.name="qcom-tsens-test"};
	f->domain=irq_domain_create("qcom-tsens-test",f->tree,node,32,&f->chip,NULL,NULL,NULL,0);
	return f->domain?0:ENOMEM;
}

static int fixture_finish(tsens_test*f,bool probed){
	int r=0,cleanup;
	if(probed){
		cleanup=f->dev->driver->remove(f->dev);
		if(cleanup)log_error("driver remove failed: %d",cleanup);
		if(!r)r=cleanup;
	}
	if(f->eeprom.registered){
		cleanup=eeprom_unregister_device(&f->eeprom);
		if(cleanup)log_error("eeprom unregister failed: %d",cleanup);
		if(!r)r=cleanup;
	}
	if(f->domain){
		cleanup=irq_domain_dispose_mappings(f->domain);
		if(cleanup)log_error("dispose mappings failed: %d",cleanup);
		if(!cleanup)cleanup=irq_domain_remove(f->domain);
		if(cleanup)log_error("domain remove failed: %d",cleanup);
		if(!r)r=cleanup;
		f->domain=NULL;
	}
	if(f->dev){
		free(f->dev->data);
		free(f->dev);
		f->dev=NULL;
	}
	return r;
}

static int cell_node(
	fdt tree,int layout,const char*name,unsigned offset,unsigned phandle
){
	fdt32_t reg[]={cpu_to_fdt32(offset),cpu_to_fdt32(4)};
	fdt32_t reference=cpu_to_fdt32(phandle);
	char node_name[40];
	int cell;
	snprintf(node_name,sizeof(node_name),"%s@%x",name,offset);
	cell=fdt_add_subnode(tree,layout,node_name);
	if(cell<0||fdt_setprop(tree,cell,"reg",reg,sizeof(reg))||
	   fdt_setprop(tree,cell,"phandle",&reference,sizeof(reference)))return -1;
	return cell;
}

static int add_calibration(tsens_test*f,const unsigned*ids,unsigned count,bool provide){
	static const eeprom_ops ops={.read=tsens_test_read};
	fdt32_t references[3+TSENS_MAX_SENSORS];
	const char*names[3+TSENS_MAX_SENSORS];
	unsigned phandle=0x700U,offset=0x10U,index=0;
	char offsets[TSENS_MAX_SENSORS][24];
	fdt tree=f->tree;
	int eeprom,layout,node;
	static const char*fixed[]={"mode","base0","base1"};
	if(count>TSENS_MAX_SENSORS)return ERANGE;
	eeprom=fdt_add_subnode(tree,0,"calibration");
	if(eeprom<0)return EIO;
	layout=fdt_add_subnode(tree,eeprom,"nvmem-layout");
	if(layout<0||fdt_setprop_string(tree,layout,"compatible","fixed-layout")||
	   fdt_setprop_u32(tree,layout,"#address-cells",1)||
	   fdt_setprop_u32(tree,layout,"#size-cells",1))return EIO;
	memzero(f->nvmem,sizeof(f->nvmem));
	nvmem_put32(f,0,3);
	nvmem_put32(f,4,500);
	nvmem_put32(f,8,800);
	for(unsigned i=0;i<ARRAY_SIZE(fixed);i++){
		if(cell_node(tree,layout,fixed[i],i*4U,phandle)<0)return EIO;
		names[index]=fixed[i];
		references[index++]=cpu_to_fdt32(phandle++);
	}
	for(unsigned i=0;i<count;i++){
		snprintf(offsets[i],sizeof(offsets[i]),"tsens_sens%u_off",ids[i]);
		nvmem_put32(f,offset,20U+i);
		if(cell_node(tree,layout,offsets[i],offset,phandle)<0)return EIO;
		names[index]=offsets[i];
		references[index++]=cpu_to_fdt32(phandle++);
		offset+=4U;
	}
	node=fdt_path_offset(tree,"/tsens");
	if(node<0||fdt_setprop(tree,node,"nvmem-cells",references,index*sizeof(*references)))
		return EIO;
	f->dev->of.node=node;
	for(unsigned i=0;i<index;i++){
		int r=i?fdt_appendprop_string(tree,node,"nvmem-cell-names",names[i]):
			fdt_setprop_string(tree,node,"nvmem-cell-names",names[i]);
		if(r)return EIO;
	}
	if(!provide)return 0;
	f->eeprom=(eeprom_device){
		.name="qcom-tsens-calibration",.ops=&ops,.priv=f,.size=sizeof(f->nvmem),
		.read_only=true,.of_fdt=f->tree,.of_node=eeprom,.of_node_valid=true,
	};
	return eeprom_register_device(&f->eeprom);
}

static int probe_device(tsens_test*f){
	return f->dev->driver->probe(f->dev);
}

static void generic_sensor_count(unsigned sensors){
	static const char*aliases[]={"tsens-upper-lower","tsens-critical"};
	static const char*combined[]={"combined"};
	tsens_test*f=zalloc(sizeof(*f));
	qcom_tsens*tsens;
	thermal_device*thermal;
	bool probed=false;
	int r,value;
	if(!f){failed++;return;}
	r=sensors==16?fixture_start(f,"qcom,ipq8074-tsens",16,0,combined,1):
		fixture_start(f,"qcom,tsens-v2",(int)sensors,0,aliases,2);
	if(r){failed++;log_error("fixture start failed: %d",r);goto out;}
	fixture_resources(f,0,TSENS_SROT_SIZE);
	if(fixture_domain(f)){failed++;log_error("domain failed");goto out;}
	SROT_REG(f,0)=TSENS_PHY_VERSION;
	SROT_REG(f,0x4)=1;
	if((r=probe_device(f))!=0){failed++;log_error("probe %u sensors failed: %d",sensors,r);goto out;}
	probed=true;
	tsens=f->dev->data;
	thermal=&tsens->thermal;
	check(tsens->sensor_count==sensors);
	check(tsens->sensor_first==0&&tsens->thermal.channels==sensors);
	TM_REG(f,PHY_STATUS(sensors-1))=0x200000U|250U;
	check(!thermal->ops->get_temp(thermal,sensors-1,&value)&&value==25000);
	check(thermal->ops->get_temp(thermal,sensors,&value)==EINVAL);
	/* A trip outside the variant's range arms its nearest threshold. */
	check(!thermal->ops->set_high_trip(thermal,0,100000));
	check((TM_REG(f,PHY_UPLOW_THRESHOLD(0))>>12&0xfffU)==1000U);
	check(!thermal->ops->set_high_trip(thermal,0,-40001));
	check((TM_REG(f,PHY_UPLOW_THRESHOLD(0))>>12&0xfffU)==(sensors==16?0U:0xe70U));
	check(!thermal->ops->set_high_trip(thermal,0,250000));
	check((TM_REG(f,PHY_UPLOW_THRESHOLD(0))>>12&0xfffU)==(sensors==16?2040U:1200U));
	if(sensors==16){
		TM_REG(f,0x10)&=~1U;
		TM_REG(f,0x8)=1U;
		check(irq_dispatch_domain(f->domain,TSENS_IRQ_UPLOW,TSENS_IRQ_UPLOW));
	}
out:
	if(fixture_finish(f,probed))failed++;
	free(f);
}

static void generic_reordered_case(void){
	static const char*aliases[]={"tsens-upper-lower","tsens-critical"};
	tsens_test*f=zalloc(sizeof(*f));
	thermal_device*thermal;
	bool probed=false;
	int value;
	if(!f){failed++;return;}
	if(fixture_start(f,"qcom,tsens-v2",4,2,aliases,2)){failed++;goto out;}
	fixture_resources(f,2,TSENS_SROT_SIZE);
	if(fixture_domain(f)){failed++;goto out;}
	SROT_REG(f,0)=TSENS_PHY_VERSION;
	SROT_REG(f,0x4)=1;
	TM_REG(f,PHY_STATUS(0))=0x200000U|123U;
	SROT_REG(f,PHY_STATUS(0))=0xdeadbeefU;
	if(probe_device(f)){failed++;log_error("reordered probe failed");goto out;}
	probed=true;
	thermal=&((qcom_tsens*)f->dev->data)->thermal;
	check(!thermal->ops->get_temp(thermal,0,&value)&&value==12300);
	check(((qcom_tsens*)f->dev->data)->irq_count==2);
	TM_REG(f,0x10)&=~1U;
	TM_REG(f,0x8)=1U;
	check(irq_dispatch_domain(f->domain,TSENS_IRQ_UPLOW,TSENS_IRQ_UPLOW));
	TM_REG(f,0x1c)&=~1U;
	TM_REG(f,0x14)=1U;
	check(irq_dispatch_domain(f->domain,TSENS_IRQ_CRIT,TSENS_IRQ_CRIT));
out:
	if(fixture_finish(f,probed))failed++;
	free(f);
}

static void ipq_variant_case(const char*compatible,unsigned count,unsigned first,
	unsigned last,const unsigned*ids){
	static const char*combined[]={"combined"};
	tsens_test*f=zalloc(sizeof(*f));
	qcom_tsens*tsens;
	thermal_device*thermal;
	bool probed=false;
	int r,value;
	if(!f){failed++;return;}
	r=fixture_start(f,compatible,(int)count,1,combined,1);
	if(r){failed++;log_error("%s fixture failed: %d",compatible,r);goto out;}
	fixture_resources(f,1,TSENS_SROT_SIZE);
	SROT_REG(f,0)=TSENS_PHY_VERSION;
	if((r=add_calibration(f,ids,count,true))!=0){failed++;log_error("cells failed: %d",r);goto out;}
	if((r=fixture_domain(f))!=0){failed++;log_error("domain failed: %d",r);goto out;}
	if((r=probe_device(f))!=0){failed++;log_error("%s probe failed: %d",compatible,r);goto out;}
	probed=true;
	tsens=f->dev->data;
	thermal=&tsens->thermal;
	check(tsens->sensor_mask==(count==5?0xf800U:0xfe00U));
	check(tsens->sensor_first==first&&tsens->sensor_last==last);
	check(tsens->sensor_count==count);
	check((SROT_REG(f,0x4)&(0xffffU<<3))==(tsens->sensor_mask<<3));
	check(SROT_REG(f,0x4)&1U);
	check((SROT_REG(f,PHY_CONVERSION(ids[0]))>>10&0x1fffU)==3072U);
	check((SROT_REG(f,PHY_CONVERSION(ids[0]))&0x3ffU)==420U);
	check((SROT_REG(f,PHY_CONVERSION(ids[count-1]))&0x3ffU)==(420U+count-1U));
	check(TM_REG(f,0x4)==7U);
	check(TM_REG(f,0x1c)==(0x40000000U|tsens->sensor_mask));
	check(TM_REG(f,0x10)==(((uint32_t)tsens->sensor_mask<<16)|tsens->sensor_mask));
	TM_REG(f,PHY_STATUS(ids[0]))=0x200000U|0xfffU;
	check(!thermal->ops->get_temp(thermal,ids[0],&value)&&value==-100);
	TM_REG(f,PHY_STATUS(ids[1]))=0x200000U|850U;
	check(!thermal->ops->get_temp(thermal,ids[1],&value)&&value==85000);
	TM_REG(f,PHY_STATUS(ids[1]))=0;
	check(thermal->ops->get_temp(thermal,ids[1],&value)==ETIMEDOUT);
	check(thermal->ops->get_temp(thermal,first-1,&value)==EINVAL);
	check(thermal->ops->get_temp(thermal,last+1,&value)==EINVAL);
	check(!thermal->ops->set_high_trip(thermal,ids[2],85000));
	check(TM_REG(f,PHY_UPLOW_THRESHOLD(ids[2]))==0x352000U);
	check(TM_REG(f,0x10)==((((uint32_t)tsens->sensor_mask<<16)&
		~((uint32_t)BIT(ids[2])<<16))|tsens->sensor_mask));
	check(!thermal->ops->set_high_trip(thermal,ids[2],204001));
	check(TM_REG(f,PHY_UPLOW_THRESHOLD(ids[2]))==0x7f8000U);
	check(!thermal->ops->set_high_trip(thermal,ids[2],-1000));
	check(!TM_REG(f,PHY_UPLOW_THRESHOLD(ids[2])));
	TM_REG(f,0x8)=(uint32_t)BIT(ids[2])<<16;
	check(irq_dispatch_domain(f->domain,TSENS_IRQ_UPLOW,TSENS_IRQ_UPLOW));
	check(TM_REG(f,0x10)==(((uint32_t)tsens->sensor_mask<<16)|tsens->sensor_mask));
	TM_REG(f,0x1c)=(0x40000000U|tsens->sensor_mask)&~(uint32_t)BIT(ids[2]);
	TM_REG(f,0x14)=BIT(ids[2]);
	check(irq_dispatch_domain(f->domain,TSENS_IRQ_UPLOW,TSENS_IRQ_UPLOW));
	check(TM_REG(f,0x1c)==(0x40000000U|tsens->sensor_mask));
	TM_REG(f,0x14)=0x80000000U;
	TM_REG(f,0x13c)=5U;
	check(irq_dispatch_domain(f->domain,TSENS_IRQ_UPLOW,TSENS_IRQ_UPLOW));
	r=f->dev->driver->remove(f->dev);
	check(!r);
	probed=false;
	check(!TM_REG(f,0x4));
	check(!(SROT_REG(f,0x4)&1U)&&(SROT_REG(f,0x4)&2U));
	check(!irq_dispatch_domain(f->domain,TSENS_IRQ_UPLOW,TSENS_IRQ_UPLOW));
out:
	if(fixture_finish(f,probed))failed++;
	free(f);
}

static void legacy_short_srot_case(void){
	static const char*aliases[]={"tsens-upper-lower","tsens-critical"};
	tsens_test*f=zalloc(sizeof(*f));
	thermal_device*thermal;
	bool probed=false;
	int value;
	if(!f){failed++;return;}
	if(fixture_start(f,"qcom,tsens-v2",-1,3,aliases,2)){failed++;goto out;}
	fixture_resources(f,3,4);
	if(fixture_domain(f)){failed++;goto out;}
	SROT_REG(f,0)=TSENS_PHY_VERSION;
	SROT_REG(f,0x4)=0xf9U;
	TM_REG(f,PHY_STATUS(4))=0x200000U|300U;
	if(probe_device(f)){failed++;log_error("legacy 4-byte SROT rejected");goto out;}
	probed=true;
	thermal=&((qcom_tsens*)f->dev->data)->thermal;
	check(((qcom_tsens*)f->dev->data)->sensor_mask==0x1fU);
	check(thermal->channel_base==0&&thermal->channels==5);
	check(!thermal->ops->get_temp(thermal,4,&value)&&value==30000);
out:
	if(fixture_finish(f,probed))failed++;
	free(f);
}

static void error_case(unsigned mode){
	static const char*names[]={"uplow","critical"};
	static const char*combined[]={"combined"};
	static const unsigned ids[]={11,12,13,14,15};
	tsens_test*f=zalloc(sizeof(*f));
	qcom_tsens*tsens;
	int r;
	if(!f){failed++;return;}
	switch(mode){
	case 0:
		r=fixture_start(f,"qcom,tsens-v2",4,0,names,2);
		if(!r){fixture_resources(f,0,TSENS_SROT_SIZE);f->tm_res.length=0x40;}
		break;
	case 1:
		r=fixture_start(f,"qcom,tsens-v2",4,1,names,2);
		if(!r)fixture_resources(f,1,4);
		break;
	case 2:
		r=fixture_start(f,"qcom,tsens-v2",4,1,names,2);
		if(!r){
			f->tm_res=(device_mem){.base=(uintptr_t)f->tm,.length=TSENS_TM_SIZE};
			f->dev->res=&f->tm_res;
		}
		break;
	case 3:
		r=fixture_start(f,"qcom,tsens-v2",-1,1,names,2);
		if(!r)fixture_resources(f,1,TSENS_SROT_SIZE);
		break;
	case 4:
		r=fixture_start(f,"qcom,ipq5332-tsens",4,1,combined,1);
		if(!r)fixture_resources(f,1,TSENS_SROT_SIZE);
		break;
	case 5:
		r=fixture_start(f,"qcom,tsens-v2",0,1,names,2);
		if(!r)fixture_resources(f,1,TSENS_SROT_SIZE);
		break;
	default:
		r=fixture_start(f,"qcom,ipq5332-tsens",5,1,combined,1);
		if(!r){
			fixture_resources(f,1,TSENS_SROT_SIZE);
			SROT_REG(f,0)=TSENS_PHY_VERSION;
			r=add_calibration(f,ids,5,false);
		}
		break;
	}
	if(r){failed++;log_error("case %u fixture failed: %d",mode,r);goto out;}
	if((r=fixture_domain(f))!=0){failed++;log_error("case %u domain failed: %d",mode,r);goto out;}
	SROT_REG(f,0)=TSENS_PHY_VERSION;
	if(mode==1)SROT_REG(f,0x4)=1;
	r=probe_device(f);
	if(mode==0)check(r==ERANGE);
	else if(mode==1)check(r==ERANGE);
	else if(mode==2)check(r==ENODEV);
	else if(mode==3)check(r==ENOENT);
	else if(mode==4)check(r==EINVAL);
	else if(mode==5)check(r==ERANGE);
	else{
		check(r==EPROBE_DEFER);
		check(!TM_REG(f,0x4)&&!(SROT_REG(f,0x4)&1U)&&(SROT_REG(f,0x4)&2U));
	}
	tsens=f->dev->data;
	check(tsens->thermal.registered==false);
out:
	if(fixture_finish(f,false))failed++;
	free(f);
}

typedef struct v01_cell{
	const char*name;
	unsigned offset,size,bits,nbits;
	uint32_t value;
	uint32_t value2;
	bool packed;
}v01_cell;

static void nvmem_pack(tsens_test*f,unsigned offset,unsigned shift,unsigned nbits,
	uint32_t value){
	unsigned bit=offset*8U+shift;
	for(unsigned i=0;i<nbits;i++)if(value&BIT(i))
		f->nvmem[(bit+i)/8U]|=(uint8_t)(1U<<((bit+i)%8U));
}

static int v01_add_cells(tsens_test*f,const v01_cell*cells,unsigned count,bool provide){
	static const eeprom_ops ops={.read=tsens_test_read};
	fdt32_t references[TSENS_MAX_SENSORS+3];
	const char*names[TSENS_MAX_SENSORS+3];
	fdt tree=f->tree;
	int eeprom,layout,node,cell;
	if(count>ARRAY_SIZE(references))return ERANGE;
	memzero(f->nvmem,sizeof(f->nvmem));
	eeprom=fdt_add_subnode(tree,0,"calibration");
	if(eeprom<0)return EIO;
	layout=fdt_add_subnode(tree,eeprom,"nvmem-layout");
	if(layout<0||fdt_setprop_string(tree,layout,"compatible","fixed-layout")||
	   fdt_setprop_u32(tree,layout,"#address-cells",1)||
	   fdt_setprop_u32(tree,layout,"#size-cells",1))return EIO;
	for(unsigned i=0;i<count;i++){
		fdt32_t reg[]={cpu_to_fdt32(cells[i].offset),cpu_to_fdt32(cells[i].size)};
		fdt32_t reference=cpu_to_fdt32(0x800U+i);
		char node_name[48];
		snprintf(node_name,sizeof(node_name),"%s@%x",cells[i].name,cells[i].offset);
		cell=fdt_add_subnode(tree,layout,node_name);
		if(cell<0||fdt_setprop(tree,cell,"reg",reg,sizeof(reg))||
		   fdt_setprop(tree,cell,"phandle",&reference,sizeof(reference)))return EIO;
		if(cells[i].packed){
			fdt32_t bits[]={cpu_to_fdt32(cells[i].bits),cpu_to_fdt32(cells[i].nbits)};
			if(fdt_setprop(tree,cell,"bits",bits,sizeof(bits)))return EIO;
			nvmem_pack(f,cells[i].offset,cells[i].bits,cells[i].nbits,cells[i].value);
		}else{
			nvmem_put32(f,cells[i].offset,cells[i].value);
			if(cells[i].size>=8)nvmem_put32(f,cells[i].offset+4U,cells[i].value2);
		}
		names[i]=cells[i].name;
		references[i]=reference;
	}
	node=fdt_path_offset(tree,"/tsens");
	if(node<0||fdt_setprop(tree,node,"nvmem-cells",references,count*sizeof(*references)))
		return EIO;
	for(unsigned i=0;i<count;i++){
		int r=i?fdt_appendprop_string(tree,node,"nvmem-cell-names",names[i]):
			fdt_setprop_string(tree,node,"nvmem-cell-names",names[i]);
		if(r)return EIO;
	}
	f->dev->of.node=node;
	if(!provide)return 0;
	f->eeprom=(eeprom_device){
		.name="qcom-tsens-v01-calibration",.ops=&ops,.priv=f,
		.size=sizeof(f->nvmem),.read_only=true,.of_fdt=f->tree,
		.of_node=eeprom,.of_node_valid=true,
	};
	return eeprom_register_device(&f->eeprom);
}

static int v01_named_cells(
	tsens_test*f,unsigned mode,uint32_t p2,bool provide,bool missing
){
	static const struct{const char*name;unsigned offset,size,bits,nbits;}table[]={
		{"base1",0xd0,1,0,7},{"s0_p1",0xd0,2,7,5},{"s0_p2",0xd1,2,4,5},
		{"s1_p1",0xd2,1,1,5},{"s1_p2",0xd2,2,6,5},{"s2_p1",0xd3,1,3,5},
		{"s2_p2",0xd4,1,0,5},{"s4_p1",0xd4,2,5,5},{"s4_p2",0xd5,1,2,5},
		{"s5_p1",0xd5,2,7,5},{"s5_p2",0xd6,2,4,5},{"base2",0xd7,1,1,7},
		{"mode",0xef,1,5,3},
	};
	v01_cell cells[ARRAY_SIZE(table)];
	unsigned count=0;
	static const uint32_t p1[]={0,1,2,3,4};
	for(unsigned i=0;i<ARRAY_SIZE(table);i++){
		if(missing&&!strcmp(table[i].name,"mode"))continue;
		cells[count]=(v01_cell){
			.name=table[i].name,.offset=table[i].offset,.size=table[i].size,
			.bits=table[i].bits,.nbits=table[i].nbits,.packed=true,
		};
		if(!strcmp(table[i].name,"base1")||!strcmp(table[i].name,"base2"))
			cells[count].value=64;
		else if(!strcmp(table[i].name,"mode"))cells[count].value=mode;
		else{
			unsigned id=table[i].name[1]-'0';
			unsigned index=id==0?0:id==1?1:id==2?2:id==4?3:4;
			cells[count].value=table[i].name[4]=='1'?p1[index]:p2;
		}
		count++;
	}
	return v01_add_cells(f,cells,count,provide);
}

static int v01_legacy_cells(tsens_test*f,bool provide){
	uint32_t calib[2]={0};
	static const uint32_t p1[]={0,1,2,3,4};
	v01_cell cells[]={
		{.name="calib",.offset=0,.size=8,.value=0},
		{.name="calib_sel",.offset=8,.size=4,.value=0},
	};
	calib[0]|=3U<<29;
	calib[0]|=64U;
	calib[0]|=p1[0]<<7;
	calib[0]|=31U<<12;
	calib[0]|=p1[1]<<17;
	calib[0]|=31U<<22;
	calib[0]|=p1[2]<<27;
	calib[1]|=31U<<0;
	calib[1]|=p1[3]<<5;
	calib[1]|=31U<<10;
	calib[1]|=p1[4]<<15;
	calib[1]|=31U<<20;
	calib[1]|=64U<<25;
	cells[0].value=calib[0];
	cells[0].value2=calib[1];
	return v01_add_cells(f,cells,ARRAY_SIZE(cells),provide);
}

#define V01_STATUS(id) (0x0030U+(id)*4U)
#define V01_CTRL(id) (0x0004U+(id)*4U)

enum{v01_named=1,v01_legacy,v01_no_provider,v01_missing_cell};

static tsens_test*v01_fixture(unsigned mode,unsigned kind,uint32_t p2){
	static const char*irqs[]={"uplow","critical"};
	tsens_test*f=zalloc(sizeof(*f));
	int r;
	if(!f)return NULL;
	r=fixture_start(f,"qcom,msm8916-tsens",5,0,irqs,2);
	if(r)goto fail;
	fixture_resources(f,0,TSENS_SROT_SIZE);
	SROT_REG(f,0)=1;
	TM_REG(f,0x5c)=1;
	if(kind==v01_named)r=v01_named_cells(f,mode,p2,true,false);
	else if(kind==v01_legacy)r=v01_legacy_cells(f,true);
	else if(kind==v01_no_provider)r=v01_named_cells(f,mode,p2,false,false);
	else if(kind==v01_missing_cell)r=v01_named_cells(f,mode,p2,true,true);
	if(r)goto fail;
	if((r=fixture_domain(f))!=0)goto fail;
	return f;
fail:
	log_error("v0.1 fixture failed: %d",r);
	fixture_finish(f,false);
	free(f);
	return NULL;
}

static void v01_common_check(tsens_test*f,qcom_tsens*tsens){
	thermal_device*thermal=&tsens->thermal;
	check(tsens->sensor_mask==0x37U&&tsens->sensor_count==5);
	check(tsens->sensor_first==0&&tsens->sensor_last==5);
	check(tsens->sensor_ids[0]==0&&tsens->sensor_ids[1]==1);
	check(tsens->sensor_ids[2]==2&&tsens->sensor_ids[3]==4);
	check(tsens->sensor_ids[4]==5&&tsens->sensor_ids[5]==UINT8_MAX);
	check(thermal->channels==6&&thermal->channel_base==0);
	check(thermal->ops->owns_channel&&
		!thermal->ops->owns_channel(thermal,3));
	check(tsens->irq_count==1&&!tsens->irq_registered[1]);
	check(!tsens->variant->ops->critical_irq);
	check(TM_REG(f,0x0)==1U);
}

static int v01_probe(tsens_test*f,const char*name,unsigned mode){
	int r=probe_device(f);
	if(r){
		failed++;
		log_error("v0.1 %s mode %u probe failed: %d",name,mode,r);
	}
	return r;
}

static void v01_named_case(unsigned mode){
	static const unsigned ids[]={0,1,2,4,5};
	static const int p1[]={512,520,528,536,544};
	static const int one_point[]={512,513,514,515,516};
	static const int slopes[]={2755,2666,2577,2488,2400};
	tsens_test*f=v01_fixture(mode,v01_named,31);
	qcom_tsens*tsens;
	thermal_device*thermal;
	bool two=mode==TSENS_CALIB_TWO_POINT||mode==TSENS_CALIB_TWO_POINT_NO_OFFSET;
	const int*codes=mode==TSENS_CALIB_ONE_POINT?one_point:p1;
	int value;
	if(!f){failed++;return;}
	if(v01_probe(f,"named",mode))goto out;
	tsens=f->dev->data;
	thermal=&tsens->thermal;
	v01_common_check(f,tsens);
	for(unsigned i=0;i<ARRAY_SIZE(ids);i++){
		unsigned id=ids[i];
		check(tsens->slope[id]>0);
		check(tsens->slope[id]==(two?slopes[i]:TSENS_SLOPE_DEFAULT));
		TM_REG(f,V01_STATUS(id))=(uint32_t)codes[i];
		check(!thermal->ops->get_temp(thermal,id,&value)&&value==30000);
		if(two){
			TM_REG(f,V01_STATUS(id))=760;
			check(!thermal->ops->get_temp(thermal,id,&value)&&value==120000);
		}
	}
	check(tsens->offset[0]==(two?429350:416000));
	check(tsens->offset[5]==(two?472000:mode==TSENS_CALIB_ONE_POINT?420000:448000));
out:
	if(fixture_finish(f,f->dev&&((qcom_tsens*)f->dev->data)->thermal.registered))failed++;
	free(f);
}

static void v01_no_calibration_case(void){
	tsens_test*f=v01_fixture(TSENS_CALIB_NONE,v01_named,31);
	qcom_tsens*tsens;
	int value;
	if(!f){failed++;return;}
	if(v01_probe(f,"none",TSENS_CALIB_NONE))goto out;
	tsens=f->dev->data;
	v01_common_check(f,tsens);
	check(tsens->slope[0]==TSENS_SLOPE_DEFAULT&&tsens->offset[0]==404000);
	TM_REG(f,V01_STATUS(0))=500;
	check(!tsens->thermal.ops->get_temp(&tsens->thermal,0,&value)&&value==30000);
	TM_REG(f,V01_STATUS(0))=400;
	check(!tsens->thermal.ops->get_temp(&tsens->thermal,0,&value)&&value==-1000);
out:
	if(fixture_finish(f,f->dev&&((qcom_tsens*)f->dev->data)->thermal.registered))failed++;
	free(f);
}

static void v01_legacy_case(void){
	tsens_test*f=v01_fixture(0,v01_legacy,0);
	qcom_tsens*tsens;
	thermal_device*thermal;
	int value;
	if(!f){failed++;return;}
	if(v01_probe(f,"legacy",TSENS_CALIB_TWO_POINT))goto out;
	tsens=f->dev->data;
	thermal=&tsens->thermal;
	v01_common_check(f,tsens);
	check(tsens->slope[0]==2755&&tsens->offset[0]==429350);
	check(tsens->slope[4]==2488&&tsens->slope[5]==2400);
	TM_REG(f,V01_STATUS(0))=512;
	check(!thermal->ops->get_temp(thermal,0,&value)&&value==30000);
	TM_REG(f,V01_STATUS(0))=760;
	check(!thermal->ops->get_temp(thermal,0,&value)&&value==120000);
out:
	if(fixture_finish(f,f->dev&&((qcom_tsens*)f->dev->data)->thermal.registered))failed++;
	free(f);
}

static void v01_runtime_case(void){
	tsens_test*f=v01_fixture(TSENS_CALIB_TWO_POINT,v01_named,31);
	qcom_tsens*tsens;
	thermal_device*thermal;
	int value;
	if(!f){failed++;return;}
	if(v01_probe(f,"runtime",TSENS_CALIB_TWO_POINT))goto out;
	tsens=f->dev->data;
	thermal=&tsens->thermal;
	v01_common_check(f,tsens);
	check(thermal->ops->get_temp(thermal,3,&value)==EINVAL);
	check(thermal->ops->get_temp(thermal,6,&value)==EINVAL);
	TM_REG(f,V01_STATUS(0))=511;
	check(!thermal->ops->get_temp(thermal,0,&value)&&value==30000);
	TM_REG(f,V01_STATUS(0))=510;
	check(!thermal->ops->get_temp(thermal,0,&value)&&value==29000);
	TM_REG(f,V01_STATUS(0))=400;
	check(!thermal->ops->get_temp(thermal,0,&value)&&value==-11000);
	check(!thermal->ops->set_high_trip(thermal,0,120000));
	check((TM_REG(f,V01_CTRL(0))>>10&0x3ffU)==759U);
	check(!thermal->ops->set_high_trip(thermal,0,-40000));
	check((TM_REG(f,V01_CTRL(0))>>10&0x3ffU)==319U);
	check(!thermal->ops->set_high_trip(thermal,5,30000));
	check((TM_REG(f,V01_CTRL(5))>>10&0x3ffU)==544U);
	check(!thermal->ops->set_high_trip(thermal,0,120001));
	check((TM_REG(f,V01_CTRL(0))>>10&0x3ffU)==759U);
	check(!thermal->ops->set_high_trip(thermal,0,-40001));
	check((TM_REG(f,V01_CTRL(0))>>10&0x3ffU)==319U);
	check(thermal->ops->set_high_trip(thermal,3,30000)==EINVAL);
	TM_REG(f,V01_CTRL(0))=0;
	TM_REG(f,V01_STATUS(0))=BIT(11)|BIT(12)|512;
	check(irq_dispatch_domain(f->domain,TSENS_IRQ_UPLOW,TSENS_IRQ_UPLOW));
	check(TM_REG(f,V01_CTRL(0))==0x300000U);
	check(!irq_dispatch_domain(f->domain,TSENS_IRQ_CRIT,TSENS_IRQ_CRIT));
	TM_REG(f,0x5c)=0;
	check(thermal->ops->get_temp(thermal,0,&value)==ETIMEDOUT);
	TM_REG(f,0x5c)=1;
out:
	if(fixture_finish(f,f->dev&&((qcom_tsens*)f->dev->data)->thermal.registered))failed++;
	free(f);
}

static void v01_defer_case(void){
	tsens_test*f=v01_fixture(TSENS_CALIB_TWO_POINT,v01_no_provider,31);
	if(!f){failed++;return;}
	check(probe_device(f)==EPROBE_DEFER);
	check(!((qcom_tsens*)f->dev->data)->thermal.registered);
	check(!TM_REG(f,0x0)&&TM_REG(f,V01_CTRL(0))==0x300000U);
	if(fixture_finish(f,false))failed++;
	free(f);
}

static void v01_missing_case(void){
	tsens_test*f=v01_fixture(TSENS_CALIB_TWO_POINT,v01_missing_cell,31);
	if(!f){failed++;return;}
	check(probe_device(f)==ENOENT);
	check(!((qcom_tsens*)f->dev->data)->thermal.registered);
	check(!TM_REG(f,0x0)&&TM_REG(f,V01_CTRL(0))==0x300000U);
	if(fixture_finish(f,false))failed++;
	free(f);
}

static void v01_slope_error_case(void){
	tsens_test*f=v01_fixture(TSENS_CALIB_TWO_POINT,v01_named,0);
	if(!f){failed++;return;}
	check(probe_device(f)==ERANGE);
	check(!((qcom_tsens*)f->dev->data)->thermal.registered);
	if(fixture_finish(f,false))failed++;
	free(f);
}

static int qcom_tsens_selftest(void){
	static const unsigned ipq5332_ids[]={11,12,13,14,15};
	static const unsigned ipq5424_ids[]={9,10,11,12,13,14,15};
	v01_named_case(TSENS_CALIB_ONE_POINT);
	v01_named_case(TSENS_CALIB_ONE_POINT_2);
	v01_named_case(TSENS_CALIB_TWO_POINT);
	v01_named_case(TSENS_CALIB_ONE_POINT_2_NO_OFFSET);
	v01_named_case(TSENS_CALIB_TWO_POINT_NO_OFFSET);
	v01_no_calibration_case();
	v01_legacy_case();
	v01_runtime_case();
	v01_defer_case();
	v01_missing_case();
	v01_slope_error_case();
	generic_sensor_count(4);
	generic_sensor_count(15);
	generic_sensor_count(15);
	generic_sensor_count(16);
	generic_sensor_count(1);
	generic_reordered_case();
	ipq_variant_case("qcom,ipq5332-tsens",5,11,15,ipq5332_ids);
	ipq_variant_case("qcom,ipq5424-tsens",7,9,15,ipq5424_ids);
	legacy_short_srot_case();
	for(unsigned i=0;i<7;i++)error_case(i);
	log_info("qcom-tsens: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_tsens,"qcom-tsens","Qualcomm TSENS variant operations",
	qcom_tsens_selftest,SELFTEST_DEFAULT);
