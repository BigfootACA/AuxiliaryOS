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

extern char qcom_pcie_fixture_dir[160];

static qcom_pcie_ep ep_state;
static device ep_device;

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
	return fdt_node_offset_by_compatible(tree,0,"qcom,sm8450-pcie-ep");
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
		int rc=fdt_node_offset_by_compatible(tree,0,"qcom,pcie-sm8450-pcie1");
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
	rcn=fdt_node_offset_by_compatible(tree,0,"qcom,pcie-sm8450-pcie1");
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

static int qcom_pcie_ep_selftest(void){
	unsigned passed=0,failed=0;
	if(!*qcom_pcie_fixture_dir)return ENODEV;
	ep_describe_cases(&passed,&failed);
	ep_role_cases(&passed,&failed);
	ep_perst_cases(&passed,&failed);
	ep_probe_cases(&passed,&failed);
	log_info("qcom-pcie-ep self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(qcom_pcie_ep,"qcom-pcie-ep","Qualcomm SM8450 PCIe endpoint lifecycle",qcom_pcie_ep_selftest,SELFTEST_ALLOW_ENODEV);
