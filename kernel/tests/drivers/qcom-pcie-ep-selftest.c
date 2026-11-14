// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../../drivers/pci/qcom-dw/endpoint/qcom-pcie-ep.h"
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<stdlib.h>
#include<kernel/fs/filesystem.h>
#undef TAG
#define TAG "qcom-pcie-ep-test"
#include<kernel/tests/selftest.h>
#include<libfdt.h>
#include<kernel/core/of.h>

extern char qcom_pcie_fixture_dir[160];

static qcom_pcie_ep ep_state;
static device ep_device;

typedef struct qcom_ep_fake_phy{
	phy lane;
	unsigned inits,exits;
}qcom_ep_fake_phy;

typedef struct qcom_ep_fake_reset{
	reset_controller controller;
}qcom_ep_fake_reset;

typedef struct qcom_ep_fixture{
	fdt tree;
	uint32_t storage[4096];
	device dev;
	device phy_dev;
	device clk_dev;
	device reset_dev;
	qcom_pcie_ep ep;
	device_mem res[QCOM_PCIE_EP_REGS];
	uint8_t*regions;
	qcom_ep_fake_phy phy;
	phy*lanes[1];
	phy_provider phy_provider;
	clk_hw clock;
	clk_hw*clock_ptrs[1];
	clk_provider clk_provider;
	qcom_ep_fake_reset reset;
}qcom_ep_fixture;

static int qcom_ep_phy_init(phy*lane){
	qcom_ep_fake_phy*fake=lane->private;
	fake->inits++;
	return 0;
}

static int qcom_ep_phy_exit(phy*lane){
	qcom_ep_fake_phy*fake=lane->private;
	fake->exits++;
	return 0;
}

static const phy_ops qcom_ep_phy_ops={
	.init=qcom_ep_phy_init,.exit_checked=qcom_ep_phy_exit,
};

static const clk_ops qcom_ep_clock_ops={};

static int qcom_ep_reset_assert(reset_controller*controller,uint32_t id){
	(void)controller;
	(void)id;
	return 0;
}

static int qcom_ep_reset_deassert(reset_controller*controller,uint32_t id){
	(void)controller;
	(void)id;
	return 0;
}

static const reset_controller_ops qcom_ep_reset_ops={
	.assert_reset=qcom_ep_reset_assert,.deassert_reset=qcom_ep_reset_deassert,
};

static int qcom_ep_fixture_init(qcom_ep_fixture*f){
	static const char*const reg_names="parf\0dbi\0elbi\0atu\0addr_space\0mmio\0dma";
	static const char*const clock_names="aux\0cfg";
	fdt32_t regs[QCOM_PCIE_EP_REGS][4];
	fdt32_t clocks[2]={cpu_to_fdt32(2),cpu_to_fdt32(2)};
	fdt32_t reset[2]={cpu_to_fdt32(3),cpu_to_fdt32(0)};
	fdt32_t phys=cpu_to_fdt32(4);
	fdt32_t lanes=cpu_to_fdt32(2);
	int root,clk,res,phy_node,node,r;
	root=clk=res=phy_node=node=-1;
	f->regions=zalloc(QCOM_PCIE_EP_REGS*0x1000U);
	if(!f->regions)return ENOMEM;
	f->tree=f->storage;
	if(fdt_create_empty_tree(f->tree,sizeof(f->storage)))return EIO;
	root=of_path_offset(f->tree,"/");
	if(root<0||fdt_setprop_u32(f->tree,root,"#address-cells",2)||
	   fdt_setprop_u32(f->tree,root,"#size-cells",2))return EIO;
	clk=fdt_add_subnode(f->tree,root,"clock@0");
	if(clk<0||fdt_setprop_u32(f->tree,clk,"phandle",2)||
	   fdt_setprop_u32(f->tree,clk,"#clock-cells",0))return EIO;
	res=fdt_add_subnode(f->tree,root,"reset@0");
	if(res<0||fdt_setprop_u32(f->tree,res,"phandle",3)||
	   fdt_setprop_u32(f->tree,res,"#reset-cells",1))return EIO;
	phy_node=fdt_add_subnode(f->tree,root,"phy@0");
	if(phy_node<0||fdt_setprop_u32(f->tree,phy_node,"phandle",4)||
	   fdt_setprop_u32(f->tree,phy_node,"#phy-cells",0))return EIO;
	node=fdt_add_subnode(f->tree,root,"pcie-ep@0");
	if(node<0)return EIO;
	for(unsigned i=0;i<QCOM_PCIE_EP_REGS;i++){
		regs[i][0]=0;
		regs[i][1]=cpu_to_fdt32(0x10000000U+i*0x1000U);
		regs[i][2]=0;
		regs[i][3]=cpu_to_fdt32(0x1000);
		f->res[i]=(device_mem){
			.base=(uintptr_t)(f->regions+i*0x1000U),
			.length=0x1000,
			.next=i+1U<QCOM_PCIE_EP_REGS?&f->res[i+1U]:NULL,
		};
	}
	if(fdt_setprop_string(f->tree,node,"compatible","qcom,sm8450-pcie-ep")||
	   fdt_setprop(f->tree,node,"reg-names",reg_names,sizeof(reg_names))||
	   fdt_setprop(f->tree,node,"reg",regs,sizeof(regs))||
	   fdt_setprop(f->tree,node,"clock-names",clock_names,sizeof(clock_names))||
	   fdt_setprop(f->tree,node,"clocks",clocks,sizeof(clocks))||
	   fdt_setprop_string(f->tree,node,"reset-names","core")||
	   fdt_setprop(f->tree,node,"resets",reset,sizeof(reset))||
	   fdt_setprop_string(f->tree,node,"phy-names","pciephy")||
	   fdt_setprop(f->tree,node,"phys",&phys,sizeof(phys))||
	   fdt_setprop_string(f->tree,node,"interrupt-names","global")||
	   fdt_setprop(f->tree,node,"num-lanes",&lanes,sizeof(lanes)))return EIO;
	clk=of_path_offset(f->tree,"/clock@0");
	res=of_path_offset(f->tree,"/reset@0");
	phy_node=of_path_offset(f->tree,"/phy@0");
	node=of_path_offset(f->tree,"/pcie-ep@0");
	if(clk<0||res<0||phy_node<0||node<0)return EIO;
	f->dev=(device){.status=DEVICE_STARTED};
	strlcpy(f->dev.id,"qcom-pcie-ep-fixture",sizeof(f->dev.id));
	f->dev.of=(of_node){.fdt=&f->tree,.node=node};
	f->dev.res=f->res;
	f->dev.data=&f->ep;
	f->phy_dev=(device){.status=DEVICE_STARTED};
	strlcpy(f->phy_dev.id,"qcom-pcie-ep-phy",sizeof(f->phy_dev.id));
	f->phy_dev.of=(of_node){.fdt=&f->tree,.node=phy_node};
	f->phy.lane=(phy){.ops=&qcom_ep_phy_ops,.private=&f->phy,
		.of_node_valid=true,.of_node=phy_node};
	f->lanes[0]=&f->phy.lane;
	f->phy_provider=(phy_provider){.dev=&f->phy_dev,.phys=f->lanes,.count=1};
	if((r=phy_provider_register(&f->phy_provider))!=0)return r;
	f->clock=(clk_hw){.name="qcom-ep-test-clock",.ops=&qcom_ep_clock_ops};
	if((r=clk_hw_register(&f->clock))!=0)return r;
	f->clock_ptrs[0]=&f->clock;
	f->clk_dev=(device){.status=DEVICE_STARTED};
	strlcpy(f->clk_dev.id,"qcom-pcie-ep-clock",sizeof(f->clk_dev.id));
	f->clk_dev.of=(of_node){.fdt=&f->tree,.node=clk};
	f->clk_provider=(clk_provider){
		.dev=&f->clk_dev,.of_fdt=f->tree,.of_node=clk,.of_node_valid=true,
		.clocks=f->clock_ptrs,.num_clocks=1,.clock_cells=0,
	};
	if((r=clk_provider_register(&f->clk_provider))!=0)return r;
	f->reset.controller=(reset_controller){
		.dev=&f->reset_dev,.ops=&qcom_ep_reset_ops,.count=1,
		.of_fdt=f->tree,.of_node=res,.of_node_valid=true,
	};
	f->reset_dev=(device){.status=DEVICE_STARTED};
	strlcpy(f->reset_dev.id,"qcom-pcie-ep-reset",sizeof(f->reset_dev.id));
	f->reset.controller.dev=&f->reset_dev;
	return reset_controller_register(&f->reset.controller);
}

static void qcom_ep_fixture_release(qcom_ep_fixture*f){
	if(f->reset.controller.registered)(void)reset_controller_unregister(&f->reset.controller);
	if(f->clk_provider.registered)(void)clk_provider_unregister(&f->clk_provider);
	(void)clk_hw_unregister(&f->clock);
	if(f->phy_provider.registered)(void)phy_provider_unregister(&f->phy_provider);
	free(f->regions);
	memzero(f,sizeof(*f));
}

static int ep_fdt_read(const char*name,void**data,size_t*size){
	char path[256];
	file*handle=NULL;
	size_t done=0;
	int r;
	*data=NULL;
	snprintf(path,sizeof(path),"%s/%s.dtb",qcom_pcie_fixture_dir,name);
	if((r=file_open(NULL,&handle,path,FILE_READ))!=0)return r;
	if((r=file_get_size(handle,size))!=0)goto out;
	if(*size<sizeof(struct fdt_header)||*size>8U*1024U*1024U){r=EINVAL;goto out;}
	if(!(*data=malloc(*size))){r=ENOMEM;goto out;}
	if((r=file_read(handle,*data,*size,&done))!=0)goto out;
	if(done!=*size||fdt_check_header(*data)||fdt_totalsize(*data)>*size)r=EINVAL;
out:
	file_close(handle);
	if(r&&*data){free(*data);*data=NULL;}
	return r;
}

static int ep_node(fdt tree){
	return of_node_offset_by_compatible(tree,0,"qcom,sm8450-pcie-ep");
}

static void ep_describe_cases(unsigned*passed,unsigned*failed){
	fdt tree=NULL;
	size_t size=0;
	int node;
	qcom_pcie_ep*ep=&ep_state;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: qcom-ep: %s",what);}}while(0)
	if(ep_fdt_read("sm8450",&tree,&size)){check(false,"reads the SM8450 fixture");return;}
	node=ep_node(tree);
	check(node>=0,"finds the SM8450 endpoint node");
	check(qcom_pcie_ep_describe(tree,node,ep)==0,"describes the endpoint binding");
	check(ep->regs[QCOM_PCIE_EP_PARF]==(void*)(uintptr_t)0x1c08000&&
		ep->sizes[QCOM_PCIE_EP_PARF]==0x3000,"maps the PARF window");
	check(ep->regs[QCOM_PCIE_EP_DBI]==(void*)(uintptr_t)0x40000000&&
		ep->sizes[QCOM_PCIE_EP_DBI]==0xf1d,"maps the DBI window");
	check(ep->regs[QCOM_PCIE_EP_ELBI]==(void*)(uintptr_t)0x40000f20&&
		ep->sizes[QCOM_PCIE_EP_ELBI]==0xa8,"maps the ELBI window");
	check(ep->regs[QCOM_PCIE_EP_ATU]==(void*)(uintptr_t)0x40001000&&
		ep->sizes[QCOM_PCIE_EP_ATU]==0x1000,"maps the iATU window");
	check(ep->regs[QCOM_PCIE_EP_ADDR_SPACE]==(void*)(uintptr_t)0x40200000&&
		ep->sizes[QCOM_PCIE_EP_ADDR_SPACE]==0x1000000,"maps the address space");
	check(ep->regs[QCOM_PCIE_EP_MMIO]==(void*)(uintptr_t)0x1c0b000&&
		ep->sizes[QCOM_PCIE_EP_MMIO]==0x1000,"maps the MMIO window");
	check(ep->regs[QCOM_PCIE_EP_DMA]==(void*)(uintptr_t)0x40002000&&
		ep->sizes[QCOM_PCIE_EP_DMA]==0x1000,"maps the DMA window");
	check(ep->clock_count==8,"counts all eight endpoint clocks");
	check(ep->irq_present[QCOM_PCIE_EP_IRQ_GLOBAL]&&
		ep->irq_present[QCOM_PCIE_EP_IRQ_DOORBELL]&&
		ep->irq_present[QCOM_PCIE_EP_IRQ_DMA],"keeps the global, doorbell and DMA IRQs");
	check(!ep->irq_present[QCOM_PCIE_EP_IRQ_PERST],
		"notes that this binding has no PERST interrupt");
	check(ep->num_lanes==2,"reads two lanes");
	fdt_delprop(tree,node,"reg-names");
	check(qcom_pcie_ep_describe(tree,node,ep)==ENODEV,
		"rejects a node without region names");
	free(tree);
	if(ep_fdt_read("sm8450",&tree,&size)){check(false,"rereads the fixture");return;}
	node=ep_node(tree);
	fdt_delprop(tree,node,"interrupt-names");
	check(qcom_pcie_ep_describe(tree,node,ep)==ENODEV,
		"requires the global endpoint interrupt");
	free(tree);
	if(ep_fdt_read("sm8450",&tree,&size)){check(false,"rereads the fixture");return;}
	node=ep_node(tree);
	{
		fdt32_t lanes=cpu_to_fdt32(17);
		fdt_setprop(tree,node,"num-lanes",&lanes,sizeof(lanes));
	}
	check(qcom_pcie_ep_describe(tree,node,ep)==ERANGE,
		"rejects an implausible lane count");
	free(tree);
	if(ep_fdt_read("sm8450",&tree,&size)){check(false,"rereads the fixture");return;}
	node=ep_node(tree);
	free(tree);
	if(ep_fdt_read("sm8450",&tree,&size)){check(false,"rereads the fixture");return;}
	{
		int rc=of_node_offset_by_compatible(tree,0,"qcom,pcie-sm8450-pcie1");
		check(rc<0||qcom_pcie_ep_describe(tree,rc,ep)==EINVAL,
			"refuses the root complex compatible on the endpoint path");
	}
	free(tree);
	#undef check
}

static void ep_role_cases(unsigned*passed,unsigned*failed){
	fdt tree=NULL;
	size_t size=0;
	qcom_pcie_ep*ep=&ep_state;
	int epn,rcn;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: qcom-ep: %s",what);}}while(0)
	if(ep_fdt_read("sm8450",&tree,&size)){check(false,"reads the role fixture");return;}
	epn=ep_node(tree);
	rcn=of_node_offset_by_compatible(tree,0,"qcom,pcie-sm8450-pcie1");
	check(epn>=0&&rcn>=0,"finds the endpoint and root complex nodes");
	if(epn<0||rcn<0){free(tree);return;}
	check(qcom_pcie_ep_describe(tree,epn,ep)==0,
		"describes the endpoint for the role check");
	memzero(&ep_device,sizeof(ep_device));
	ep_device.of=(of_node){.fdt=&tree,.node=epn};
	ep->dev=&ep_device;
	check(qcom_pcie_ep_roles(ep)==0,
		"ignores the disabled root complex in the SM8450 device tree");
	fdt_setprop_string(tree,rcn,"status","okay");
	check(qcom_pcie_ep_roles(ep)==EBUSY,
		"rejects an enabled root complex on the same registers");
	fdt_setprop_string(tree,rcn,"status","disabled");
	check(qcom_pcie_ep_roles(ep)==0,
		"clears the role conflict once the root complex is disabled");
	ep->regs[QCOM_PCIE_EP_PARF]=NULL;
	check(qcom_pcie_ep_roles(ep)==0,
		"skips the overlap check when no endpoint window is known");
	free(tree);
	#undef check
}

static void ep_perst_cases(unsigned*passed,unsigned*failed){
	qcom_pcie_ep*ep=&ep_state;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: qcom-ep: %s",what);}}while(0)
	memzero(ep,sizeof(*ep));
	check(ep->perst_events==0&&!ep->link_up,"starts with PERST deasserted");
	qcom_pcie_ep_perst(ep,true);
	check(ep->perst_asserted&&!ep->link_up&&ep->dwc.link_up==false&&ep->perst_events==1,
		"marks the link down when PERST asserts");
	qcom_pcie_ep_perst(ep,true);
	check(ep->perst_events==2&&!ep->link_up,"counts a repeated assertion");
	qcom_pcie_ep_perst(ep,false);
	check(!ep->perst_asserted&&ep->link_up&&ep->dwc.link_up&&ep->perst_events==3,
		"reports the link up when PERST deasserts");
	qcom_pcie_ep_perst(NULL,true);
	check(true,"ignores a PERST event without driver state");
	#undef check
}

static void ep_probe_cases(unsigned*passed,unsigned*failed){
	fdt tree=NULL;
	size_t size=0;
	int node;
	qcom_pcie_ep*ep=&ep_state;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: qcom-ep: %s",what);}}while(0)
	if(ep_fdt_read("sm8450",&tree,&size)){check(false,"reads the probe fixture");return;}
	node=ep_node(tree);
	if(node<0){check(false,"finds the probe node");free(tree);return;}
	memzero(&ep_device,sizeof(ep_device));
	ep_device.of=(of_node){.fdt=&tree,.node=node};
	strlcpy(ep_device.id,"qcom-pcie-ep-test",sizeof(ep_device.id));
	ep_device.data=ep;
	check(qcom_pcie_ep_probe(&ep_device)==ENODEV&&!ep->registered&&!ep->dwc.epc.registered,
		"rolls back a probe without mapped regions");
	check(ep->dev==&ep_device,"keeps the device for a retried probe");
	check(qcom_pcie_ep_remove(ep)==0&&!ep->registered,
		"removes a partially probed endpoint");
	free(tree);
	#undef check
}

static void ep_partial_probe_cases(unsigned*passed,unsigned*failed){
	qcom_ep_fixture*f=zalloc(sizeof(*f));
	qcom_pcie_ep*ep=f?&f->ep:NULL;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: qcom-ep unwind: %s",what);}}while(0)
	if(!f){check(false,"allocates the endpoint unwind fixture");return;}
	if(qcom_ep_fixture_init(f)){
		check(false,"builds the endpoint unwind fixture");
		qcom_ep_fixture_release(f);
		free(f);
		return;
	}
	check(qcom_pcie_ep_probe(&f->dev)!=0,
		"fails the probe when the global interrupt is unavailable");
	check(!ep->registered&&!ep->clocks[0]&&!ep->clocks[1]&&!ep->clocks_resolved,
		"drops every resolved clock after a partial probe");
	check(!ep->core_reset&&!ep->lane&&!ep->lane_initialized,
		"drops the reset and PHY after a partial probe");
	check(f->phy.lane.get_count==0&&f->phy_provider.active_ops==0,
		"returns the PHY reference after a partial probe");
	check(qcom_pcie_ep_probe(&f->dev)!=0&&f->phy.lane.get_count==0&&
		!ep->clocks_resolved,"does not accumulate resources across probe retries");
	qcom_ep_fixture_release(f);
	free(f);
	#undef check
}

static int qcom_ep_test_set_bar(pci_epc*epc,uint8_t function,unsigned bar,
	uint64_t addr,size_t size,unsigned flags){
	(void)epc;
	(void)function;
	(void)bar;
	(void)addr;
	(void)size;
	(void)flags;
	return 0;
}

static const pci_epc_ops qcom_ep_test_epc_ops={
	.set_bar=qcom_ep_test_set_bar,
};

static void ep_remove_error_cases(unsigned*passed,unsigned*failed){
	qcom_ep_fixture*f=zalloc(sizeof(*f));
	qcom_pcie_ep*ep=f?&f->ep:NULL;
	phy*lane=NULL;
	int r=0;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: qcom-ep unwind: %s",what);}}while(0)
	if(!f){check(false,"allocates the endpoint remove fixture");return;}
	if(qcom_ep_fixture_init(f)){
		check(false,"builds the endpoint remove fixture");
		qcom_ep_fixture_release(f);
		free(f);
		return;
	}
	ep->dev=&f->dev;
	ep->num_lanes=2;
	ep->clocks[0]=clk_get_index(&f->dev,0);
	ep->clocks_resolved=ep->clocks[0]?1U:0U;
	ep->core_reset=reset_control_get(&f->dev,"core");
	ep->lane=phy_get(&f->dev,"pciephy");
	lane=ep->lane;
	if(ep->lane&&!phy_init(ep->lane))ep->lane_initialized=true;
	ep->dwc.epc=(pci_epc){
		.name="qcom-ep-remove-test",.ops=&qcom_ep_test_epc_ops,
		.max_functions=1,.num_bars=1,
	};
	check(ep->clocks_resolved==1,"acquires the clock for the remove fixture");
	check(ep->core_reset!=NULL,"acquires the reset for the remove fixture");
	check(ep->lane!=NULL,"acquires the PHY for the remove fixture");
	check(ep->lane_initialized,"initializes the PHY for the remove fixture");
	check(pci_epc_register(&ep->dwc.epc)==0,"registers the fixture EPC");
	ep->registered=true;
	check(pci_epc_get("qcom-ep-remove-test")==&ep->dwc.epc,
		"takes a second EPC reference");
	r=qcom_pcie_ep_remove(ep);
	check(r==EBUSY,"reports the EPC unregister failure");
	check(ep->registered,"keeps the registered EPC for a retry");
	check(lane&&lane->init_count==0&&lane->get_count==0&&
		f->phy_provider.active_ops==0,"exits and puts the PHY after the failure");
	check(!ep->core_reset&&!ep->clocks_resolved&&!ep->clocks[0],
		"puts the reset and clocks after the failure");
	pci_epc_put(&ep->dwc.epc);
	check(pci_epc_unregister(&ep->dwc.epc)==0,"releases the retained EPC");
	qcom_ep_fixture_release(f);
	free(f);
	#undef check
}

static int qcom_pcie_ep_selftest(void){
	unsigned passed=0,failed=0;
	if(!*qcom_pcie_fixture_dir)return ENODEV;
	ep_describe_cases(&passed,&failed);
	ep_role_cases(&passed,&failed);
	ep_perst_cases(&passed,&failed);
	ep_probe_cases(&passed,&failed);
	ep_partial_probe_cases(&passed,&failed);
	ep_remove_error_cases(&passed,&failed);
	log_info("qcom-pcie-ep self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(qcom_pcie_ep,"qcom-pcie-ep","Qualcomm SM8450 PCIe endpoint lifecycle",qcom_pcie_ep_selftest,SELFTEST_ALLOW_ENODEV);
