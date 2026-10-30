/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "qcom-pmic-dt-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/fs/filesystem.h>
#include<kernel/soc/spmi.h>
#include<kernel/tests/selftest.h>
#include"qcom-pmic-fixture.h"

#define PMIC_FIXTURE_PATH "/pmic-fixtures"

static bool pmic_dt_required;
REGISTER_CMDLINE(pmic_dt_fixture_required){
	.key="pmic_dt_required",.type=cmd_cb_bool,
	.target.boolean=&pmic_dt_required,.val_len=sizeof(pmic_dt_required),
};

static bool pmic_arb_compatible(fdt tree,int node){
	static const char*suffixes[]={
		"spmi-pmic-arb","x1e80100-spmi-pmic-arb","glymur-spmi-pmic-arb",
		"kaanapali-spmi-pmic-arb","canoe-spmi-pmic-arb",
	};
	for(int index=0;;index++){
		const char*item=fdt_stringlist_get(tree,node,"compatible",index,NULL);
		if(!item)break;
		for(size_t i=0;i<ARRAY_SIZE(suffixes);i++)
			if(!strncmp(item,"qcom,",5)&&!strcmp(item+5,suffixes[i]))return true;
	}
	return false;
}

static bool validate_irq(fdt tree,int node){
	int length=fdt_getprop(tree,node,"interrupts",&length)?length:0;
	return !length||!(length%4);
}

static int validate_resources(fdt tree,int node,unsigned*controllers){
	of_node of={.fdt=&tree,.node=node};
	int names=fdt_stringlist_count(tree,node,"reg-names");
	bool core=fdt_stringlist_search(tree,node,"reg-names","core")>=0;
	bool cnfg=fdt_stringlist_search(tree,node,"reg-names","cnfg")>=0;
	uint64_t base,size;
	if(names<=0||(!core&&!cnfg)){
		log_error("resource names: count %d core %d cnfg %d",names,core,cnfg);
		return EINVAL;
	}
	for(int index=0;index<names;index++)
		if(!of_get_reg(&of,index,&base,&size)||!size){
			log_error("resource %d/%d is invalid",index,names);
			return EINVAL;
		}
	if(!validate_irq(tree,node)){
		log_error("interrupt property has an invalid length");
		return EINVAL;
	}
	(*controllers)++;
	return 0;
}

static int validate_pmic_nodes(fdt tree,int parent,unsigned*pmics,unsigned*channels,unsigned*irqs){
	int r;
	uint32_t address_cells=1,value;
	if(fdt_getprop_u32(tree,parent,"#address-cells",0,&value)==0)
		address_cells=value;
	if(!address_cells||address_cells>2){
		log_error("invalid address cells %u",address_cells);
		return EINVAL;
	}
	for(int node=fdt_first_subnode(tree,parent);node>=0;node=fdt_next_subnode(tree,node)){
		bool pmic=fdt_node_check_compatible(tree,node,"qcom,spmi-pmic")==0;
		int reg_length=0;
		const fdt32_t*reg=fdt_getprop(tree,node,"reg",&reg_length);
		int irq_length=fdt_getprop(tree,node,"interrupts",&irq_length)?irq_length:0;
		if(irq_length){
			if(irq_length%16){
				log_error("node %s: interrupt length %d",fdt_get_name(tree,node,NULL),irq_length);
				return EINVAL;
			}
			(*irqs)++;
		}
		if(pmic){
			uint32_t sid;
			if(!reg||reg_length<(int)(address_cells*sizeof(*reg))||
				fdt_getprop_u32(tree,node,"reg",0,&sid)<0||sid>=SPMI_MAX_SLAVE_ID){
				log_error("node %s: invalid PMIC SID",fdt_get_name(tree,node,NULL));
				return EINVAL;
			}
			(*pmics)++;
		}else if(reg){
			uint32_t address;
			if(reg_length==sizeof(uint32_t)&&
				fdt_getprop_u32(tree,node,"reg",0,&address)==0&&address>UINT16_MAX){
				log_error("node %s: peripheral address %#x",fdt_get_name(tree,node,NULL),address);
				return EINVAL;
			}
			if(reg_length==sizeof(uint32_t))(*channels)++;
		}
		if((r=validate_pmic_nodes(tree,node,pmics,channels,irqs)))return r;
	}
	return 0;
}

static int validate_pmic_tree(fdt tree,int controller,unsigned*pmics,unsigned*channels,unsigned*irqs){
	unsigned before=*pmics;
	int r=validate_pmic_nodes(tree,controller,pmics,channels,irqs);
	return r?:(*pmics>before?0:ENODEV);
}

static int validate_dtb(fdt tree,const char*name){
	unsigned controllers=0,pmics=0,channels=0,irqs=0;
	int depth=0,node,r,header=fdt_check_header(tree);
	if(header||fdt_totalsize(tree)>0x400000U){
		log_error("%s: FDT header %d totalsize %u",name,header,fdt_totalsize(tree));
		return EINVAL;
	}
	for(node=fdt_next_node(tree,-1,&depth);node>=0;node=fdt_next_node(tree,node,&depth)){
		if(!fdt_is_enabled(tree,node)||!pmic_arb_compatible(tree,node))continue;
		if((r=validate_resources(tree,node,&controllers))){log_error("%s: controller resources: %s",name,strerror(r));return r;}
		for(int child=fdt_first_subnode(tree,node);child>=0;child=fdt_next_subnode(tree,child)){
			if(!fdt_is_enabled(tree,child)||!pmic_arb_compatible(tree,child))continue;
			if((r=validate_resources(tree,child,&controllers))){log_error("%s: bus resources: %s",name,strerror(r));return r;}
		}
		if((r=validate_pmic_tree(tree,node,&pmics,&channels,&irqs))){log_error("%s: PMIC tree: %s",name,strerror(r));return r;}
	}
	if(!controllers){log_error("%s: no SPMI arbiter",name);return ENODEV;}
	if(!pmics){log_error("%s: no PMIC",name);return ENODEV;}
	log_debug("%s: %u controllers, %u PMICs, %u peripherals, %u IRQ owners",name,controllers,pmics,channels,irqs);
	return 0;
}

static int read_fixture(const char*name,fdt*tree){
	char path[160];
	file*handle=NULL;
	void*data=NULL;
	size_t size=0,done=0;
	int r;
	if(snprintf(path,sizeof(path),PMIC_FIXTURE_PATH"/%s",name)>=sizeof(path))return ENAMETOOLONG;
	if((r=file_open(NULL,&handle,path,FILE_READ)))return r;
	if((r=file_get_size(handle,&size)))goto out;
	if(size<sizeof(struct fdt_header)||size>0x400000U){r=EINVAL;goto out;}
	if(!(data=malloc(size))){r=ENOMEM;goto out;}
	if((r=file_read(handle,data,size,&done)))goto out;
	if(done!=size){r=EIO;goto out;}
	*tree=data;
	data=NULL;
out:
	file_unref(handle);
	free(data);
	return r;
}

static int qcom_pmic_fixture_selftest(void){
	qcom_pmic_fixture*fixture=NULL,*second=NULL;
	device consumer={0};
	spmi_device spmi={0};
	uint8_t first[]={1,2,3,4},second_data[]={9,8,7,6},readback[9]={0};
	uint8_t nine[]={0,1,2,3,4,5,6,7,8},masked=0xa5,invalid;
	fdt tree=NULL;
	unsigned passed=0,failed=0;
	int r=ENOMEM;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if(!(tree=zalloc(4096))||!(fixture=zalloc(sizeof(*fixture)))||
		!(second=zalloc(sizeof(*second))))goto out;
	if(fdt_create_empty_tree(tree,4096)){r=EINVAL;goto out;}
	check(qcom_pmic_fixture_init(NULL,tree,0,"invalid")==EINVAL);
	check(qcom_pmic_fixture_init(fixture,NULL,0,"invalid")==EINVAL);
	if((r=qcom_pmic_fixture_init(fixture,tree,0,"pmic-mock"))!=0)goto out;
	check(!strcmp(fixture->controller.name,"pmic-mock"));
	if((r=qcom_pmic_fixture_register(fixture))!=0)goto out;
	check(fixture->registered);
	check(qcom_pmic_fixture_register(fixture)==EINVAL);
	if((r=qcom_pmic_fixture_init(second,tree,0,"pmic-mock-duplicate"))!=0)goto out;
	check(qcom_pmic_fixture_register(second)==EEXIST);
	check(!qcom_pmic_fixture_unregister(second));

	qcom_pmic_fixture_clear_events(fixture);
	check(!qcom_pmic_fixture_fill(fixture,0,0xff,first,sizeof(first)));
	check(fixture->event_count==1&&fixture->events[0].type==QCOM_PMIC_FIXTURE_WRITE&&
		fixture->events[0].sid==0&&fixture->events[0].address==0xff&&
		fixture->events[0].length==sizeof(first));
	check(!qcom_pmic_fixture_fill(fixture,1,0xff,second_data,sizeof(second_data)));
	memzero(readback,sizeof(readback));
	check(!qcom_pmic_fixture_read(fixture,0,0xff,readback,sizeof(first)));
	check(!memcmp(readback,first,sizeof(first))&&readback[4]==0);
	check(!qcom_pmic_fixture_read(fixture,1,0xff,readback,sizeof(second_data)));
	check(!memcmp(readback,second_data,sizeof(second_data)));
	check(fixture->event_count==4&&fixture->events[2].type==QCOM_PMIC_FIXTURE_READ&&
		fixture->events[2].sid==0&&fixture->events[3].type==QCOM_PMIC_FIXTURE_READ&&
		fixture->events[3].sid==1&&
		fixture->events[3].opcode==SPMI_CMD_EXT_READL);

	check(qcom_pmic_fixture_fill(NULL,0,0,first,1)==EINVAL);
	check(qcom_pmic_fixture_fill(fixture,QCOM_PMIC_FIXTURE_SIDS,0,first,1)==EINVAL);
	check(qcom_pmic_fixture_fill(fixture,0,0,NULL,1)==EINVAL);
	check(qcom_pmic_fixture_fill(fixture,0,0xffff,first,2)==EINVAL);
	check(qcom_pmic_fixture_read(fixture,0,0xffff,&invalid,2)==EINVAL);
	check(qcom_pmic_fixture_set_fault(fixture,-1,0,EIO,0,0)==EINVAL);
	check(qcom_pmic_fixture_set_fault(fixture,QCOM_PMIC_FIXTURE_SIDS,0,EIO,0,0)==EINVAL);
	check(qcom_pmic_fixture_set_fault(fixture,0,65536,EIO,0,0)==EINVAL);

	consumer.of=(of_node){.fdt=&tree,.node=0};
	check(!qcom_pmic_fixture_bind(fixture,&spmi,&consumer,consumer.of,3));
	check(qcom_pmic_fixture_bind(fixture,NULL,&consumer,consumer.of,3)==EINVAL);
	check(qcom_pmic_fixture_bind(fixture,&spmi,&consumer,consumer.of,
		QCOM_PMIC_FIXTURE_SIDS)==EINVAL);
	qcom_pmic_fixture_clear_events(fixture);
	check(!spmi_write(&spmi,0x400,nine,sizeof(nine)));
	check(fixture->event_count==2&&fixture->events[0].length==8&&
		fixture->events[1].address==0x408&&fixture->events[1].length==1);
	check(!qcom_pmic_fixture_read(fixture,3,0x400,readback,sizeof(nine))&&
		!memcmp(readback,nine,sizeof(nine)));
	qcom_pmic_fixture_clear_events(fixture);
	check(!spmi_command(&spmi,SPMI_CMD_RESET));
	check(fixture->event_count==1&&fixture->events[0].type==QCOM_PMIC_FIXTURE_COMMAND&&
		fixture->events[0].opcode==SPMI_CMD_RESET&&fixture->events[0].sid==3);

	check(!qcom_pmic_fixture_fill(fixture,3,0x420,&masked,1));
	qcom_pmic_fixture_clear_events(fixture);
	check(!spmi_update_bits(&spmi,0x420,0x0f,0x0a));
	check(fixture->event_count==2&&fixture->events[0].type==QCOM_PMIC_FIXTURE_READ&&
		fixture->events[1].type==QCOM_PMIC_FIXTURE_WRITE);
	check(!qcom_pmic_fixture_read(fixture,3,0x420,&invalid,1)&&invalid==0xaa);

	check(!qcom_pmic_fixture_set_fault(fixture,3,0x440,EIO,0,0));
	check(spmi_update_bits(&spmi,0x440,0xf0,0x50)==EIO);
	check(!qcom_pmic_fixture_read(fixture,3,0x420,&invalid,1)&&invalid==0xaa);
	check(!qcom_pmic_fixture_set_fault(fixture,3,0x430,0,EIO,0));
	check(spmi_write(&spmi,0x430,nine,1)==EIO);
	check(!qcom_pmic_fixture_any_fault(fixture,EIO,0,0));
	check(qcom_pmic_fixture_read(fixture,4,0x600,&invalid,1)==EIO);

	if((r=qcom_pmic_fixture_unregister(fixture))!=0)goto out;
	check(!fixture->registered&&!fixture->chunks&&!fixture->chunk_count);
	r=failed?EIO:0;
out:
	if(fixture&&fixture->registered)qcom_pmic_fixture_unregister(fixture);
	free(second);
	free(fixture);
	free(tree);
	log_info("PMIC fixture self test done: %u passed, %u failed",passed,failed);
	return r;
	#undef check
}

static int qcom_pmic_dt_tree_selftest(void){
	fdt tree=NULL;
	unsigned passed=0,failed=0;
	int arb,pmic,peripheral,r=ENOMEM;
	fdt32_t arb_reg[8]={
		cpu_to_fdt32(0),cpu_to_fdt32(0x1000),
		cpu_to_fdt32(0),cpu_to_fdt32(0x1000),
		cpu_to_fdt32(0),cpu_to_fdt32(0x2000),
		cpu_to_fdt32(0),cpu_to_fdt32(0x2100),
	};
	fdt32_t pmic_reg[2]={cpu_to_fdt32(0),cpu_to_fdt32(0)};
	fdt32_t irq[4]={
		cpu_to_fdt32(0),cpu_to_fdt32(8),
		cpu_to_fdt32(0),cpu_to_fdt32(3),
	};
	fdt32_t bad_irq[3]={cpu_to_fdt32(0),cpu_to_fdt32(8),cpu_to_fdt32(0)};
	const char*arb_names="core\0cnfg";
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if(!(tree=zalloc(8192)))goto out;
	if(fdt_create_empty_tree(tree,8192)||
		fdt_setprop_u32(tree,0,"#address-cells",2)||
		fdt_setprop_u32(tree,0,"#size-cells",2)||
		(arb=fdt_add_subnode(tree,0,"spmi@0"))<0||
		fdt_setprop_string(tree,arb,"compatible","qcom,spmi-pmic-arb")||
		fdt_setprop(tree,arb,"reg-names",arb_names,sizeof("core\0cnfg"))||
		fdt_setprop(tree,arb,"reg",arb_reg,sizeof(arb_reg))||
		fdt_setprop_u32(tree,arb,"#address-cells",2)||
		fdt_setprop_u32(tree,arb,"#size-cells",0)||
		fdt_setprop(tree,arb,"interrupts",irq,sizeof(irq))||
		(pmic=fdt_add_subnode(tree,arb,"pmic@0"))<0||
		fdt_setprop_string(tree,pmic,"compatible","qcom,spmi-pmic")||
		fdt_setprop(tree,pmic,"reg",pmic_reg,sizeof(pmic_reg))||
		fdt_setprop_u32(tree,pmic,"#address-cells",1)||
		fdt_setprop_u32(tree,pmic,"#size-cells",0)||
		fdt_setprop(tree,pmic,"interrupts",irq,sizeof(irq))||
		(peripheral=fdt_add_subnode(tree,pmic,"peripheral@800"))<0||
		fdt_setprop_u32(tree,peripheral,"reg",0x800)
	){r=EINVAL;goto out;}
	check(!validate_dtb(tree,"valid synthetic fixture"));
	check(fdt_setprop_string(tree,arb,"compatible",
				 "qcom,canoe-spmi-pmic-arb")==0&&
		!validate_dtb(tree,"canoe arbiter"));
	check(fdt_setprop_string(tree,arb,"compatible",
				 "qcom,kaanapali-spmi-pmic-arb")==0&&
		!validate_dtb(tree,"kaanapali arbiter"));
	check(fdt_setprop_string(tree,arb,"compatible","qcom,spmi-pmic-arb")==0);

	check(fdt_setprop_u32(tree,arb,"#address-cells",3)==0&&
		validate_dtb(tree,"wrong address cells")==EINVAL);
	check(fdt_setprop_u32(tree,arb,"#address-cells",2)==0);
	pmic_reg[0]=cpu_to_fdt32(SPMI_MAX_SLAVE_ID);
	check(fdt_setprop(tree,pmic,"reg",pmic_reg,sizeof(pmic_reg))==0&&
		validate_dtb(tree,"out-of-range SID")==EINVAL);
	pmic_reg[0]=cpu_to_fdt32(0);
	check(fdt_setprop(tree,pmic,"reg",pmic_reg,sizeof(pmic_reg))==0);
	check(fdt_setprop_u32(tree,peripheral,"reg",UINT16_MAX+1U)==0&&
		validate_dtb(tree,"out-of-range peripheral")==EINVAL);
	check(fdt_setprop_u32(tree,peripheral,"reg",0x800)==0);
	check(fdt_setprop(tree,pmic,"interrupts",bad_irq,sizeof(bad_irq))==0&&
		validate_dtb(tree,"partial interrupt tuple")==EINVAL);
	check(fdt_setprop(tree,pmic,"interrupts",irq,sizeof(irq))==0);
	check(fdt_delprop(tree,arb,"compatible")==0&&
		validate_dtb(tree,"missing arbiter")==ENODEV);
	r=failed?EIO:0;
out:
	free(tree);
	log_info("PMIC DT tree self test done: %u passed, %u failed",passed,failed);
	return r;
	#undef check
}

static int qcom_pmic_dt_selftest(void){
	file*directory=NULL;
	char name[FILE_NAME_MAX];
	unsigned fixtures=0,passed=0,failed=0;
	int r;
	#define check(c,what) do{if(c)passed++;else{failed++;log_error("FAIL: %s",what);}}while(0)
	if((r=qcom_pmic_fixture_selftest()))return r;
	if((r=qcom_pmic_dt_tree_selftest()))return r;
	if((r=file_open(NULL,&directory,PMIC_FIXTURE_PATH,FILE_READ))){
		if(r==ENOENT&&pmic_dt_required){log_error("FAIL: PMIC DT fixtures are required");return ENOENT;}
		return ENOTSUP;
	}
	for(size_t index=0;!file_readdir(directory,index,name,sizeof(name));index++){
		fdt tree=NULL;
		size_t length=strlen(name);
		if(length<5||strcmp(name+length-4,".dtb"))continue;
		fixtures++;
		r=read_fixture(name,&tree);
		if(r)log_error("%s: read fixture: %s",name,strerror(r));
		else r=validate_dtb(tree,name);
		if(r)log_error("%s: validation result: %s",name,strerror(r));
		check(!r,r?"reject an invalid PMIC fixture":"validate controller, bus, SID and IRQ data");
		free(tree);
	}
	file_unref(directory);
	check(fixtures,"load at least one PMIC fixture");
	log_info("PMIC DT self test done: %u fixtures, %u passed, %u failed",fixtures,passed,failed);
	return failed?EIO:0;
	#undef check
}

REGISTER_DRIVER_SELFTEST(qcom_pmic_dt,"qcom-pmic-dt","Qualcomm PMIC DT resource fixtures",qcom_pmic_dt_selftest,SELFTEST_ALLOW_ENOTSUP);
