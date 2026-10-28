// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../../drivers/pci/qcom-dw/qcom-dw-pcie.h"
#undef TAG
#define TAG "qcom-pcie-sid-test"
#include<kernel/tests/selftest.h>

typedef struct qcom_sid_fixture{
	qcom_pcie pcie;
	device dev;
	qcom_pcie_cfg cfg;
}qcom_sid_fixture;

static qcom_sid_fixture qcom_sid_state;

static const qcom_pcie_cfg* qcom_sid_match(const char*compatible){
	const driver*drv=driver_find_by_id("qcom-dw-pcie");
	if(!drv)return NULL;
	for(const of_match*match=drv->of;match&&match->compatible;match++)
		if(!strcmp(match->compatible,compatible))return match->data;
	return NULL;
}

static int qcom_sid_tree(fdt*out,const uint32_t*map,unsigned entries){
	fdt tree;
	fdt32_t*property;
	size_t length=entries*4U*sizeof(fdt32_t);
	size_t size=length+4096U;
	if(!(tree=malloc(size)))return ENOMEM;
	if(fdt_create_empty_tree(tree,size)){free(tree);return EIO;}
	if(map){
		if(!(property=malloc(length))){free(tree);return ENOMEM;}
		for(unsigned i=0;i<entries*4U;i++)property[i]=cpu_to_fdt32(map[i]);
		if(fdt_setprop(tree,0,"iommu-map",property,(int)length)){free(property);free(tree);return EIO;}
		free(property);
	}
	*out=tree;
	return 0;
}

static int qcom_sid_setup(qcom_pcie*pcie,device*dev,qcom_pcie_cfg*cfg,fdt*tree,uint8_t*parf,size_t size){
	memzero(pcie,sizeof(*pcie));
	memzero(dev,sizeof(*dev));
	*cfg=(qcom_pcie_cfg){.ip=QCOM_PCIE_1_9_0,.config_sid=true};
	dev->of=(of_node){.fdt=tree,.node=0};
	strlcpy(dev->id,"qcom-pcie-sid-test",sizeof(dev->id));
	pcie->dev=dev;
	pcie->cfg=cfg;
	pcie->parf=parf;
	pcie->parf_size=size;
	return 0;
}

static uint32_t qcom_sid_slot(qcom_pcie*pcie,unsigned hash){
	return mmio_read32(pcie->parf+PARF_BDF_TO_SID_TABLE_N+hash*4U);
}

static void qcom_sid_vectors(unsigned*passed,unsigned*failed){
	uint32_t map[]={0x0100,0x20,0x800,1, 0x0200,0x20,0x802,1};
	uint8_t*parf=zalloc(0x3000);
	qcom_pcie*pcie=&qcom_sid_state.pcie;
	device*dev=&qcom_sid_state.dev;
	qcom_pcie_cfg*cfg=&qcom_sid_state.cfg;
	fdt tree=NULL;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: sid: %s",what);}}while(0)
	if(!parf||qcom_sid_tree(&tree,map,ARRAY_SIZE(map)/4U)){
		check(false,"builds the vector fixture");free(parf);free(tree);return;
	}
	qcom_sid_setup(pcie,dev,cfg,&tree,parf,0x3000);
	check(qcom_pcie_config_sid(pcie)==0,"maps the known BDF vectors");
	check(qcom_sid_slot(pcie,0x15)==0x01000000,"hashes BDF 0x0100 to slot 0x15");
	check(qcom_sid_slot(pcie,0x2a)==0x02000200,"hashes BDF 0x0200 to slot 0x2a with the SID delta");
	check(mmio_read32(parf+PARF_BDF_TO_SID_CFG)==0,"clears the bypass bit");
	free(parf);
	free(tree);
	#undef check
}

static void qcom_sid_collision(unsigned*passed,unsigned*failed){
	uint32_t map[]={0x0100,0x20,0x800,1, 0x0100,0x20,0x801,1};
	uint8_t*parf=zalloc(0x3000);
	qcom_pcie*pcie=&qcom_sid_state.pcie;
	device*dev=&qcom_sid_state.dev;
	qcom_pcie_cfg*cfg=&qcom_sid_state.cfg;
	fdt tree=NULL;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: sid: %s",what);}}while(0)
	if(!parf||qcom_sid_tree(&tree,map,ARRAY_SIZE(map)/4U)){
		check(false,"builds the collision fixture");free(parf);free(tree);return;
	}
	qcom_sid_setup(pcie,dev,cfg,&tree,parf,0x3000);
	check(qcom_pcie_config_sid(pcie)==0,"maps colliding BDFs");
	check(qcom_sid_slot(pcie,0x15)==0x01000016,"links a full hash to its next slot");
	check(qcom_sid_slot(pcie,0x16)==0x01000100,"writes the colliding entry at the next slot");
	free(parf);
	free(tree);
	#undef check
}

static void qcom_sid_wrap(unsigned*passed,unsigned*failed){
	uint32_t map[]={0x0048,0x20,0x800,1, 0x014f,0x20,0x801,1};
	uint8_t*parf=zalloc(0x3000);
	qcom_pcie*pcie=&qcom_sid_state.pcie;
	device*dev=&qcom_sid_state.dev;
	qcom_pcie_cfg*cfg=&qcom_sid_state.cfg;
	fdt tree=NULL;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: sid: %s",what);}}while(0)
	if(!parf||qcom_sid_tree(&tree,map,ARRAY_SIZE(map)/4U)){
		check(false,"builds the wrap fixture");free(parf);free(tree);return;
	}
	qcom_sid_setup(pcie,dev,cfg,&tree,parf,0x3000);
	check(qcom_pcie_config_sid(pcie)==0,"maps hashes at the table end");
	check(qcom_sid_slot(pcie,0xff)==0x00480001,"wraps the collision chain from 255 to 1");
	check(qcom_sid_slot(pcie,0x01)==0x014f0100,"writes the wrapped colliding entry at slot 1");
	free(parf);
	free(tree);
	#undef check
}

static void qcom_sid_full(unsigned*passed,unsigned*failed){
	unsigned entries=257;
	uint32_t*map=zalloc(entries*4U*sizeof(uint32_t));
	uint8_t*parf=zalloc(0x3000);
	qcom_pcie*pcie=&qcom_sid_state.pcie;
	device*dev=&qcom_sid_state.dev;
	qcom_pcie_cfg*cfg=&qcom_sid_state.cfg;
	fdt tree=NULL;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: sid: %s",what);}}while(0)
	if(!map||!parf){
		check(false,"builds the full table fixture");free(map);free(parf);free(tree);return;
	}
	for(unsigned i=0;i<entries;i++){
		map[i*4U]=0x0100;
		map[i*4U+1U]=0x20;
		map[i*4U+2U]=0x800;
		map[i*4U+3U]=1;
	}
	if(qcom_sid_tree(&tree,map,entries)){
		check(false,"builds the full table fixture");free(map);free(parf);free(tree);return;
	}
	qcom_sid_setup(pcie,dev,cfg,&tree,parf,0x3000);
	check(qcom_pcie_config_sid(pcie)==ENOSPC,"reports a full hash table");
	free(map);
	free(parf);
	free(tree);
	#undef check
}

static void qcom_sid_cycle(unsigned*passed,unsigned*failed){
	unsigned entries=256;
	uint32_t*map=zalloc(entries*4U*sizeof(uint32_t));
	uint8_t*parf=zalloc(0x3000);
	qcom_pcie*pcie=&qcom_sid_state.pcie;
	device*dev=&qcom_sid_state.dev;
	qcom_pcie_cfg*cfg=&qcom_sid_state.cfg;
	fdt tree=NULL;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: sid cycle: %s",what);}}while(0)
	if(!map||!parf){
		check(false,"builds the cycle fixture");free(map);free(parf);return;
	}
	map[0]=0x0048;map[1]=0x20;map[2]=0x800;map[3]=1;
	for(unsigned i=1;i<entries;i++){
		map[i*4U]=0x00d9;
		map[i*4U+1U]=0x20;
		map[i*4U+2U]=0x800;
		map[i*4U+3U]=1;
	}
	if(qcom_sid_tree(&tree,map,entries)){
		check(false,"builds the cycle fixture");free(map);free(parf);free(tree);return;
	}
	qcom_sid_setup(pcie,dev,cfg,&tree,parf,0x3000);
	check(qcom_pcie_config_sid(pcie)==ENOSPC,"reports the exhausted hash table");
	check(qcom_sid_slot(pcie,0xff)==0x00480000,
		"does not wrap a saturated chain back onto its head");
	check(qcom_sid_slot(pcie,0xfe)==0x00d90000,
		"leaves the existing chain tail unchanged after ENOSPC");
	free(map);
	free(parf);
	free(tree);
	#undef check
}

static void qcom_sid_errors(unsigned*passed,unsigned*failed){
	uint32_t range[]={0x0100,0x20,0x800,1, 0x0200,0x20,0x900,1};
	uint32_t wide[]={0x10000,0x20,0x800,1};
	uint8_t*parf=zalloc(0x3000);
	qcom_pcie*pcie=&qcom_sid_state.pcie;
	device*dev=&qcom_sid_state.dev;
	qcom_pcie_cfg*cfg=&qcom_sid_state.cfg;
	fdt tree=NULL;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: sid: %s",what);}}while(0)
	if(!parf||qcom_sid_tree(&tree,range,ARRAY_SIZE(range)/4U)){
		check(false,"builds the range fixture");free(parf);free(tree);return;
	}
	qcom_sid_setup(pcie,dev,cfg,&tree,parf,0x3000);
	check(qcom_pcie_config_sid(pcie)==ERANGE,"rejects a SID delta beyond 255");
	free(tree);
	if(qcom_sid_tree(&tree,wide,ARRAY_SIZE(wide)/4U)){
		check(false,"builds the BDF fixture");free(parf);free(tree);return;
	}
	qcom_sid_setup(pcie,dev,cfg,&tree,parf,0x3000);
	check(qcom_pcie_config_sid(pcie)==ERANGE,"rejects a BDF above 16 bits");
	free(tree);
	if(qcom_sid_tree(&tree,range,ARRAY_SIZE(range)/4U)){
		check(false,"rebuilds the short PARF fixture");free(parf);free(tree);return;
	}
	qcom_sid_setup(pcie,dev,cfg,&tree,parf,0x1000);
	check(qcom_pcie_config_sid(pcie)==EFAULT,"rejects a short PARF mapping");
	free(tree);
	free(parf);
	if(!(parf=zalloc(0x3000))||qcom_sid_tree(&tree,NULL,0)){
		check(false,"builds the absent map fixture");free(parf);free(tree);return;
	}
	qcom_sid_setup(pcie,dev,cfg,&tree,parf,0x3000);
	check(qcom_pcie_config_sid(pcie)==0,"accepts an absent iommu-map");
	for(unsigned i=0;i<0x3000;i++)if(parf[i]){check(false,"writes without an iommu-map");break;}
	free(tree);
	if(qcom_sid_tree(&tree,range,ARRAY_SIZE(range)/4U)){
		check(false,"rebuilds the disabled SID fixture");free(parf);free(tree);return;
	}
	qcom_sid_setup(pcie,dev,cfg,&tree,parf,0x3000);
	cfg->config_sid=false;
	check(qcom_pcie_config_sid(pcie)==0,"skips SID setup for a profile without it");
	for(unsigned i=0;i<0x3000;i++)if(parf[i]){check(false,"writes for a profile without SID setup");break;}
	free(parf);
	free(tree);
	#undef check
}

static void qcom_sid_profiles(unsigned*passed,unsigned*failed){
	const qcom_pcie_cfg*wide=qcom_sid_match("qcom,pcie-sa8775p");
	const qcom_pcie_cfg*ecam=qcom_sid_match("qcom,pcie-sm8750");
	const qcom_pcie_cfg*sm8550=qcom_sid_match("qcom,pcie-sm8550");
	const qcom_pcie_cfg*sc8280xp=qcom_sid_match("qcom,pcie-sc8280xp");
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: profile: %s",what);}}while(0)
	check(wide&&wide->ip==QCOM_PCIE_1_34_0&&wide->no_l0s,"1.34 keeps L0s disabled");
	check(ecam&&ecam->ip==QCOM_PCIE_1_9_0&&ecam->ecam_window,"SM8750 keeps its ECAM profile");
	check(sm8550&&sm8550->ip==QCOM_PCIE_1_9_0&&!sm8550->ecam_window,"the SM8550 fallback keeps the plain 1.9 profile");
	check(sc8280xp&&sc8280xp->ip==QCOM_PCIE_1_21_0&&!sc8280xp->config_sid,"SC8280XP stays off the 1.9 SID path");
	#undef check
}

static int qcom_pcie_sid_selftest(void){
	unsigned passed=0,failed=0;
	qcom_sid_vectors(&passed,&failed);
	qcom_sid_collision(&passed,&failed);
	qcom_sid_wrap(&passed,&failed);
	qcom_sid_full(&passed,&failed);
	qcom_sid_cycle(&passed,&failed);
	qcom_sid_errors(&passed,&failed);
	qcom_sid_profiles(&passed,&failed);
	log_info("qcom-pcie-sid self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(qcom_pcie_sid,"qcom-pcie-sid","Qualcomm PCIe stream ID mapping and modern profiles",qcom_pcie_sid_selftest,SELFTEST_ALLOW_ENODEV);
