// SPDX-License-Identifier: GPL-2.0-only
#include "../../drivers/pci/qcom-dw/qcom-dw-pcie.h"
#include<kernel/core/of.h>
#include <kernel/tests/selftest.h>

struct pcie_resource_test{
	uint64_t storage[5][512];
	fdt tree;
	device provider_dev,host_dev;
	icc_provider provider;
	void*nodes[4];
	qcom_pcie pcie;
	device_mem resources[5];
	unsigned checks,failed,sets,trees;
	uint32_t average[2],peak[2];
	int vote_error;
	uint32_t dbi[1024],parf[3072],phy[16],elbi[4];
	int reset_events[4];
	unsigned reset_events_count;
};

static struct pcie_resource_test fixture;
static const qcom_pcie_cfg native_cfg={.ip=QCOM_PCIE_1_9_0,.config_sid=true};
static const qcom_pcie_cfg downstream_cfg={.ip=QCOM_PCIE_2_7_0,.downstream_binding=true,.config_sid=true};

static void check(bool ok,const char*message){
	fixture.checks++;
	if(!ok){
		fixture.failed++;
		log_error("PCIe resource self-test: %s",message);
	}
}

static int vote(icc_provider*provider,const icc_path*path,const icc_endpoint*source,
	const icc_endpoint*destination,uint32_t average,uint32_t peak,bool releasing){
	struct pcie_resource_test*test=provider->data;
	unsigned index=source->args[0]/2;
	(void)path;
	(void)destination;
	if(index>=2)return EINVAL;
	test->sets++;
	if(test->vote_error&&!releasing)return test->vote_error;
	test->average[index]=average;
	test->peak[index]=peak;
	return 0;
}

static int make_tree(bool downstream,bool bad_name){
	struct pcie_resource_test*test=&fixture;
	const char native_names[]="pcie-mem\0cpu-pcie";
	fdt32_t paths[]={cpu_to_fdt32(1),0,cpu_to_fdt32(1),cpu_to_fdt32(1),
		cpu_to_fdt32(1),cpu_to_fdt32(2),cpu_to_fdt32(1),cpu_to_fdt32(3)};
	int node;
	memzero(&test->pcie,sizeof(test->pcie));
	if(test->trees>=ARRAY_SIZE(test->storage))return EBUSY;
	test->tree=test->storage[test->trees++];
	if(fdt_create_empty_tree(test->tree,sizeof(test->storage[0])))return EIO;
	node=fdt_add_subnode(test->tree,0,"provider");
	if(node<0||fdt_setprop_u32(test->tree,node,"phandle",1)||
		fdt_setprop_u32(test->tree,node,"#interconnect-cells",1))return EIO;
	node=fdt_add_subnode(test->tree,0,"host");
	if(node<0||fdt_setprop(test->tree,node,"interconnects",paths,downstream?16:32))return EIO;
	if(bad_name){
		if(fdt_setprop_string(test->tree,node,"interconnect-names",downstream?"missing":"pcie-mem"))return EIO;
	}else if(downstream){
		if(fdt_setprop_string(test->tree,node,"interconnect-names","icc_path"))return EIO;
	}else if(fdt_setprop(test->tree,node,"interconnect-names",native_names,sizeof(native_names)))return EIO;
	test->host_dev.of=(of_node){.fdt=&test->tree,.node=of_path_offset(test->tree,"/host")};
	test->provider_dev.of=(of_node){.fdt=&test->tree,.node=of_path_offset(test->tree,"/provider")};
	strlcpy(test->host_dev.id,"qcom-pcie-resource-test",sizeof(test->host_dev.id));
	test->provider_dev.status=DEVICE_STARTED;
	test->pcie.dev=&test->host_dev;
	test->pcie.cfg=downstream?&downstream_cfg:&native_cfg;
	for(unsigned i=0;i<4;i++)test->nodes[i]=&test->nodes[i];
	test->provider=(icc_provider){.dev=&test->provider_dev,.cells=1,
		.xlate=icc_provider_onecell_xlate,.set=vote,.nodes=test->nodes,.num_nodes=4,.data=test};
	return icc_provider_register(&test->provider);
}

static int test_vote(bool downstream,bool bad_name,int error){
	struct pcie_resource_test*test=&fixture;
	int r=make_tree(downstream,bad_name);
	if(r)return r;
	test->vote_error=error;
	test->sets=0;
	r=qcom_pcie_interconnect_init(&test->pcie);
	if(bad_name){
		check(r==ENOENT&&!test->sets&&!test->pcie.icc_mem&&!test->pcie.icc_cpu,
			"missing ICC names fail before voting and release all path references");
	}else if(error){
		check(r==error&&!test->pcie.icc_mem&&!test->pcie.icc_cpu,
			"an ICC vote error propagates with no retained path");
	}else if(downstream){
		check(!r&&test->sets==1&&test->pcie.icc_mem&&!test->pcie.icc_cpu&&
			test->average[0]==500&&test->peak[0]==800,
			"downstream uses only icc_path and the vendor boot bandwidth vote");
	}else{
		check(!r&&test->sets==2&&test->pcie.icc_mem&&test->pcie.icc_cpu&&
			test->peak[0]==250000&&test->peak[1]==1,
			"mainline acquires the separate pcie-mem and cpu-pcie paths");
	}
	qcom_pcie_interconnect_release(&test->pcie);
	check(!test->pcie.icc_mem&&!test->pcie.icc_cpu,"path release clears both handles");
	return icc_provider_unregister(&test->provider);
}

static int test_bindings(void){
	struct pcie_resource_test*test=&fixture;
	const char names[]="parf\0phy\0dm_core\0iatu\0conf";
	int node=of_path_offset(test->tree,"/host");
	if(fdt_setprop(test->tree,node,"reg-names",names,sizeof(names)))return EIO;
	test->host_dev.of.node=of_path_offset(test->tree,"/host");
	test->host_dev.res=test->resources;
	test->pcie.cfg=&downstream_cfg;
	test->pcie.host.bus_end=1;
	for(unsigned i=0;i<5;i++){
		test->resources[i]=(device_mem){.base=0x100000+i*0x10000,
			.real=0x100000+i*0x10000,.length=0x1000,
			.next=i==4?NULL:&test->resources[i+1]};
	}
	check(!qcom_pcie_map_resources(&test->pcie)&&test->pcie.atu_res==&test->resources[3]&&
		test->pcie.atu==(uint8_t*)(uintptr_t)test->resources[3].base,
		"the downstream iatu region is mapped separately from dm_core");
	node=of_path_offset(test->tree,"/host");
	if(fdt_setprop_string(test->tree,node,"reg-names","pcie_sm"))return EIO;
	if(fdt_setprop_string(test->tree,node,"compatible","qcom,pci-msm")||
		fdt_setprop_string(test->tree,node,"qcom,drv-name","cesta")||
		fdt_setprop_u32(test->tree,node,"cell-index",0))return EIO;
	test->host_dev.of.node=of_path_offset(test->tree,"/host");
	memzero(&test->pcie,sizeof(test->pcie));
	test->pcie.dev=&test->host_dev;
	test->pcie.cfg=&downstream_cfg;
	check(qcom_pcie_get_resources(&test->pcie)==EPROBE_DEFER&&!test->pcie.clock_count,
		"clockless CESTA controllers defer until the clock provider is ready");
	check(!qcom_pcie_probe_failed(&test->pcie,"controller resources",ENOTSUP,true)&&
		!test->host_dev.remove_pending&&!test->pcie.host_registered,
		"downstream enumeration failure preserves the controller without publishing a PCI domain");
	check(qcom_pcie_probe_failed(&test->pcie,"controller resources",EPROBE_DEFER,true)==EPROBE_DEFER,
		"a supplier deferral still uses the driver's deferred probe path");
	check(qcom_pcie_probe_failed(&test->pcie,"controller resources",ENOENT,false)==ENOENT,
		"a required controller resource error still propagates outside deferred enumeration");
	return 0;
}

static int reset_assert(reset_controller*controller,uint32_t id){
	(void)controller;
	if(fixture.reset_events_count>=4)return EOVERFLOW;
	fixture.reset_events[fixture.reset_events_count++]=(int)id+1;
	return 0;
}

static int reset_deassert(reset_controller*controller,uint32_t id){
	(void)controller;
	if(fixture.reset_events_count>=4)return EOVERFLOW;
	fixture.reset_events[fixture.reset_events_count++]=-(int)id-1;
	return 0;
}

static int test_training_config(void){
	struct pcie_resource_test*test=&fixture;
	qcom_pcie*pcie=&test->pcie;
	int node=of_path_offset(test->tree,"/host"),r;
	static const reset_controller_ops ops={.assert_reset=reset_assert,.deassert_reset=reset_deassert};
	reset_controller controller={.dev=&test->provider_dev,.ops=&ops,.count=2};
	fdt32_t sequence[]={0,cpu_to_fdt32(0x42),0};
	check(!qcom_pcie_parse_host(pcie,test->tree,node)&&!pcie->max_link_speed&&!pcie->num_lanes,
		"downstream without explicit limits leaves hardware speed and width intact");
	if(fdt_setprop_u32(test->tree,node,"qcom,target-link-speed",3)||
		fdt_setprop_u32(test->tree,node,"qcom,target-link-width",2))return EIO;
	check(!qcom_pcie_parse_host(pcie,test->tree,node)&&pcie->max_link_speed==3&&pcie->num_lanes==2,
		"downstream target speed and width aliases are parsed");
	if(fdt_setprop_u32(test->tree,node,"max-link-speed",1)||fdt_setprop_u32(test->tree,node,"num-lanes",1))return EIO;
	check(!qcom_pcie_parse_host(pcie,test->tree,node)&&pcie->max_link_speed==1&&pcie->num_lanes==1,
		"standard DT limits take priority over downstream aliases");
	pcie->dbi=(void*)test->dbi;pcie->dbi_size=sizeof(test->dbi);
	pcie->parf=(void*)test->parf;pcie->parf_size=sizeof(test->parf);
	pcie->phy=(void*)test->phy;pcie->phy_size=sizeof(test->phy);
	pcie->max_link_speed=pcie->num_lanes=0;
	mmio_write16(pcie->dbi+PCI_STATUS,PCI_STATUS_CAP_LIST);
	mmio_write8(pcie->dbi+PCI_CAPABILITY_LIST,0x70);
	mmio_write8(pcie->dbi+0x70,PCI_CAP_ID_EXP);
	mmio_write32(pcie->dbi+0x70+PCI_EXP_LNKCAP,3|(2<<4));
	check(!qcom_pcie_setup_root(pcie)&&pcie->max_link_speed==3&&pcie->num_lanes==2&&
		(qcom_pcie_dbi_read32(pcie,PCIE_LINK_WIDTH_SPEED_CONTROL)&PCIE_LINK_WIDTH_MASK)==(2U<<8),
		"hardware Gen3 x2 capability supplies absent downstream limits");
	pcie->elbi=(void*)test->elbi;pcie->elbi_size=sizeof(test->elbi);
	mmio_write16(pcie->dbi+0x70+PCI_EXP_LNKSTA,PCI_EXP_LNKSTA_DLLLA);
	check(!qcom_pcie_link_up(pcie),"downstream link-up requires XMLH as well as DLL activity");
	test->elbi[ELBI_SYS_STTS/4]=BIT(10);
	check(qcom_pcie_link_up(pcie),"matching XMLH and DLL activity confirm link-up");
	{
		uint32_t value=0;
		pcie->host.bus_end=2;
		pcie->host.sysdata=pcie;
		check(qcom_pcie_config_read(&pcie->host,1,PCI_DEVFN(1,0),0,4,&value)==ENODEV&&
			value==UINT32_MAX&&qcom_pcie_config_write(&pcie->host,1,PCI_DEVFN(1,0),0,4,0)==ENODEV,
			"CFG0 rejects nonzero slots before programming the iATU");
	}
	if(fdt_setprop_u32(test->tree,node,"qcom,aux-clk-freq",20)||
		fdt_setprop_u32(test->tree,node,"qcom,eq-pset-req-vec",0x20)||
		fdt_setprop_u32(test->tree,node,"qcom,eq-fmdc-t-min-phase23",13))return EIO;
	qcom_pcie_dbi_write32(pcie,0x100,0x19|(1<<16));
	qcom_pcie_dbi_write32(pcie,PCIE_GEN3_EQ_CONTROL,0x80000007);
	check(!qcom_pcie_post_init_downstream(pcie)&&
		qcom_pcie_dbi_read32(pcie,PCIE_AUX_CLK_FREQ_REG)==20&&
		qcom_pcie_dbi_read32(pcie,PCIE_GEN3_EQ_CONTROL)==0x80002007&&
		(qcom_pcie_dbi_read32(pcie,PCIE_GEN3_EQ_FB_MODE_DIR_CHANGE)&31)==13&&
		qcom_pcie_dbi_read32(pcie,0x10c)==0x55555555&&
		!(qcom_pcie_dbi_read32(pcie,PCIE_MISC_CONTROL_1)&PCIE_DBI_RO_WR_EN),
		"Gen3 equalization uses DT fields, preserves other bits and restores RO protection");
	if(fdt_setprop(test->tree,node,"qcom,phy-sequence",sequence,sizeof(sequence))||
		fdt_setprop_u32(test->tree,node,"qcom,phy-status-offset",4)||
		fdt_setprop_u32(test->tree,node,"qcom,phy-status-bit",32))return EIO;
	check(qcom_pcie_parse_downstream_resources(pcie)==ERANGE,"invalid PHY status bit is rejected");
	if(fdt_setprop_u32(test->tree,node,"qcom,phy-status-bit",2))return EIO;
	check(!qcom_pcie_parse_downstream_resources(pcie)&&pcie->phy_status_bit==2&&
		pcie->perst_delay_us==1000,"PHY status and PERST timing come from the binding");
	if((r=reset_controller_register(&controller)))return r;
	for(unsigned i=0;i<2;i++){
		pcie->resets[i]=reset_control_get_from_provider(&test->host_dev,&test->provider_dev,i);
		if(!pcie->resets[i])return errno?:EIO;
		pcie->reset_count++;
	}
	pcie->pipe_clock_index=UINT_MAX;
	check(!qcom_pcie_enable_downstream_resources(pcie)&&test->reset_events_count==4&&
		test->reset_events[0]==1&&test->reset_events[1]==2&&
		test->reset_events[2]==-2&&test->reset_events[3]==-1&&test->phy[0]==0x42,
		"all resets assert before reverse release and the original PHY sequence runs");
	for(unsigned i=0;i<pcie->reset_count;i++)reset_control_put(pcie->resets[i]);
	pcie->reset_count=0;
	return reset_controller_unregister(&controller);
}

static int test_sid(void){
	struct pcie_resource_test*test=&fixture;
	qcom_pcie*pcie=&test->pcie;
	fdt32_t map[]={cpu_to_fdt32(0x100),cpu_to_fdt32(1),cpu_to_fdt32(0x1401),cpu_to_fdt32(1)};
	int node=of_path_offset(test->tree,"/host");
	if(fdt_setprop(test->tree,node,"iommu-map",map,sizeof(map)))return EIO;
	for(unsigned downstream=0;downstream<2;downstream++){
		pcie->cfg=downstream?&downstream_cfg:&native_cfg;
		test->parf[PARF_BDF_TO_SID_CFG/4]=0xa5;
		test->parf[0x250/4]=0x55;
		check(!qcom_pcie_config_sid(pcie)&&test->parf[0x2054/4]==0x01000000&&
			test->parf[PARF_BDF_TO_SID_CFG/4]==0xa4&&test->parf[0x250/4]==0x55,
			"both bindings use CRC SID routing without an explicit SID base");
		if(fdt_setprop_u32(test->tree,node,"qcom,smmu-sid-base",0x1400))return EIO;
		check(!qcom_pcie_config_sid(pcie)&&test->parf[0x2054/4]==0x01000100,
			"explicit SID base retains the endpoint offset when the root is absent");
		if(fdt_delprop(test->tree,node,"qcom,smmu-sid-base"))return EIO;
	}
	return 0;
}

static int qcom_pcie_selftest(void){
	int r;
	if((r=test_vote(true,false,0)))return r;
	if((r=test_vote(false,false,0)))return r;
	if((r=test_vote(true,true,0)))return r;
	if((r=test_vote(false,true,0)))return r;
	if((r=test_vote(true,false,ENOENT)))return r;
	if((r=test_bindings()))return r;
	if((r=test_training_config()))return r;
	if((r=test_sid()))return r;
	log_info("PCIe resource self-test: %u checks, %u failures",fixture.checks,fixture.failed);
	return fixture.failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_pcie,"qcom-pcie","Qualcomm PCIe resource bindings",
	qcom_pcie_selftest,SELFTEST_DEFAULT);
