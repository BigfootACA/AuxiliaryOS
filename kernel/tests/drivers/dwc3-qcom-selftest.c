// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "dwc3-qcom-test"
#include"../../drivers/usb/dwc3/dwc3-qcom.h"
#include"../../drivers/usb/dwc3/dwc3-host/dwc3-host.h"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/soc/clock.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/misc/qcom-eud.h"

#define TEST_QSCRATCH_WORDS (QCOM_DWC3_QSCRATCH_SIZE/4U)
#define TEST_HS_PHY_CTRL    0x10U
#define TEST_SS_PHY_CTRL    0x30U
#define TEST_GENERAL_CFG    0x08U
#define TEST_UTMI_CLK_SEL   BIT(0)
#define TEST_PHYSTATUS_SW   BIT(3)
#define TEST_UTMI_CLK_DIS   BIT(8)
#define TEST_VBUS_VALID     BIT(20)
#define TEST_LANE_POWER     BIT(24)
#define TEST_SESSION_SEL    BIT(28)

typedef struct dwc3_qcom_test{
	fdt tree;
	uint8_t blob[8192];
	irq_chip chip;
	irq_domain*domain;
	device_mem mem[14];
	device flat,legacy,legacy_child,vendor,vendor_child;
	device truncated,overflow,twice,twice_child_a,twice_child_b;
	device no_irq,duplicate,deferred,generic,generic_child;
	device vendor_min,vendor_min_child;
	device opt_irq,legacy_nores,legacy_nores_child,sdm660;
	unsigned passed,failed;
}dwc3_qcom_test;

typedef struct dwc3_qcom_vbus_test{
	uint32_t words[TEST_QSCRATCH_WORDS];
	unsigned hs_writes,ss_writes;
	bool fail_hs, fail_ss, drop_vbus;
}dwc3_qcom_vbus_test;

static void check(dwc3_qcom_test*test,bool ok,const char*message){
	if(ok)test->passed++;
	else{
		test->failed++;
		log_error("FAIL: %s",message);
	}
}

static uint32_t vbus_read(void*context,uint32_t offset){
	dwc3_qcom_vbus_test*vbus=context;
	if(offset>=sizeof(vbus->words))return 0;
	return vbus->words[offset/sizeof(uint32_t)];
}

static void vbus_write(void*context,uint32_t offset,uint32_t value){
	dwc3_qcom_vbus_test*vbus=context;
	if(offset>=sizeof(vbus->words))return;
	if(offset==TEST_HS_PHY_CTRL){
		vbus->hs_writes++;
		if(vbus->fail_hs){
			vbus->fail_hs=false;
			return;
		}
		if(vbus->drop_vbus){
			vbus->drop_vbus=false;
			value&=~TEST_VBUS_VALID;
		}
	}else if(offset==TEST_SS_PHY_CTRL){
		vbus->ss_writes++;
		if(vbus->fail_ss){
			vbus->fail_ss=false;
			return;
		}
	}
	vbus->words[offset/sizeof(uint32_t)]=value;
}

static int test_node(dwc3_qcom_test*test,const char*name,const char*compatible,uint32_t irq){
	int node=fdt_add_subnode(test->tree,0,name);
	fdt32_t cells[]={cpu_to_fdt32(1),cpu_to_fdt32(irq)};
	size_t length=strlen(compatible)+1U;
	size_t total=length+strlen(compatible+length)+1U;
	if(node<0||fdt_setprop(test->tree,node,"compatible",compatible,(int)total))return EIO;
	if(irq!=UINT32_MAX&&fdt_setprop(test->tree,node,"interrupts-extended",cells,sizeof(cells)))
		return EIO;
	return node;
}

static int test_child(dwc3_qcom_test*test,int parent,const char*name,uint32_t irq){
	int node=fdt_add_subnode(test->tree,parent,name);
	fdt32_t cells[]={cpu_to_fdt32(1),cpu_to_fdt32(irq)};
	if(node<0||fdt_setprop_string(test->tree,node,"compatible","snps,dwc3"))return EIO;
	if(fdt_setprop(test->tree,node,"interrupts-extended",cells,sizeof(cells)))return EIO;
	return node;
}

static void test_bind(device*dev,dwc3_qcom_test*test,int node,device_mem*mem){
	*dev=(device){0};
	dev->of=(of_node){.fdt=&test->tree,.node=node};
	dev->res=mem;
}

static int test_fixture(dwc3_qcom_test*test){
	static const char legacy_names[]="core_base\0tcsr_dyn_en_dis";
	int intc,late,legacy,vendor,twice,generic,vendor_min,node;
	test->tree=test->blob;
	if(fdt_create_empty_tree(test->blob,sizeof(test->blob)))return EIO;
	intc=fdt_add_subnode(test->tree,0,"intc");
	if(intc<0||fdt_setprop_u32(test->tree,intc,"#interrupt-cells",1)||
	   fdt_setprop_u32(test->tree,intc,"phandle",1))return EIO;
	late=fdt_add_subnode(test->tree,0,"intc-late");
	if(late<0||fdt_setprop_u32(test->tree,late,"#interrupt-cells",1)||
	   fdt_setprop_u32(test->tree,late,"phandle",2))return EIO;
	if((node=test_node(test,"flat","qcom,test-flat-dwc3\0qcom,snps-dwc3",3))<0)return node;
	if((node=test_node(test,"truncated","qcom,test-flat-dwc3\0qcom,snps-dwc3",4))<0)return node;
	if((node=test_node(test,"overflow","qcom,test-flat-dwc3\0qcom,snps-dwc3",5))<0)return node;
	if((node=test_node(test,"no-irq","qcom,test-flat-dwc3\0qcom,snps-dwc3",
		UINT32_MAX))<0)return node;
	if((node=test_node(test,"duplicate","qcom,test-flat-dwc3\0qcom,snps-dwc3",6))<0)
		return node;
	if(fdt_setprop(test->tree,node,"compatible",
		"qcom,test-flat-dwc3\0qcom,snps-dwc3\0snps,dwc3",
		sizeof("qcom,test-flat-dwc3\0qcom,snps-dwc3\0snps,dwc3")))return EIO;
	if((node=test_node(test,"deferred","qcom,test-flat-dwc3\0qcom,snps-dwc3",7))<0)return node;
	{
		fdt32_t cells[]={cpu_to_fdt32(2),cpu_to_fdt32(7)};
	if(fdt_setprop(test->tree,node,"interrupts-extended",cells,sizeof(cells)))return EIO;
	}
	if((node=test_node(test,"opt-irq","qcom,test-flat-dwc3\0qcom,snps-dwc3",
		UINT32_MAX))<0)return node;
	{
		static const char names[]="dwc_usb3\0dp_hs_phy_irq";
		fdt32_t cells[]={cpu_to_fdt32(1),cpu_to_fdt32(20),
			cpu_to_fdt32(99),cpu_to_fdt32(21)};
		if(fdt_setprop(test->tree,node,"interrupts-extended",cells,
			sizeof(cells))||
		   fdt_setprop(test->tree,node,"interrupt-names",names,
			sizeof(names)))return EIO;
	}
	generic=fdt_add_subnode(test->tree,0,"generic");
	if(generic<0||test_child(test,generic,"usb@600000",13)<0)return EIO;
	legacy=test_node(test,"legacy","qcom,sdm845-dwc3\0qcom,dwc3",UINT32_MAX);
	if(legacy<0||test_child(test,legacy,"usb@21000000",8)<0)return EIO;
	vendor=test_node(test,"vendor","qcom,dwc-usb3-msm",UINT32_MAX);
	if(vendor<0||fdt_setprop(test->tree,vendor,"reg-names",legacy_names,
		sizeof(legacy_names)))return EIO;
	if(test_child(test,vendor,"usb@31000000",9)<0)return EIO;
	twice=test_node(test,"twice","qcom,dwc3",UINT32_MAX);
	if(twice<0||test_child(test,twice,"usb@41000000",10)<0||
	   test_child(test,twice,"usb@42000000",11)<0)return EIO;
	vendor_min=test_node(test,"vendor-min","qcom,dwc-usb3-msm",UINT32_MAX);
	if(vendor_min<0||fdt_setprop_string(test->tree,vendor_min,"reg-names",
		"core_base"))return EIO;
	if(test_child(test,vendor_min,"usb@51000000",12)<0)return EIO;
	legacy=test_node(test,"legacy-nores","qcom,dwc3",UINT32_MAX);
	if(legacy<0||test_child(test,legacy,"usb@61000000",14)<0)return EIO;
	int sdm660=test_node(test,"sdm660","qcom,sdm660-dwc3\0qcom,dwc3",
		UINT32_MAX);
	if(sdm660<0||test_child(test,sdm660,"usb@71000000",15)<0)return EIO;
	intc=of_path_offset(test->tree,"/intc");
	if(intc<0)return intc;
	test->chip=(irq_chip){.name="dwc3-qcom-test"};
	test->domain=irq_domain_create("dwc3-qcom-test",test->tree,intc,64,
		&test->chip,NULL,test,NULL,0);
	if(!test->domain)return errno?:ENOMEM;
	test_bind(&test->flat,test,of_path_offset(test->tree,"/flat"),&test->mem[0]);
	test_bind(&test->truncated,test,of_path_offset(test->tree,"/truncated"),&test->mem[1]);
	test_bind(&test->overflow,test,of_path_offset(test->tree,"/overflow"),&test->mem[2]);
	test_bind(&test->no_irq,test,of_path_offset(test->tree,"/no-irq"),&test->mem[3]);
	test_bind(&test->duplicate,test,of_path_offset(test->tree,"/duplicate"),&test->mem[4]);
	test_bind(&test->deferred,test,of_path_offset(test->tree,"/deferred"),&test->mem[5]);
	test_bind(&test->generic,test,of_path_offset(test->tree,"/generic"),NULL);
	test_bind(&test->generic_child,test,of_path_offset(test->tree,"/generic/usb@600000"),NULL);
	test->generic_child.parent=&test->generic;
	test_bind(&test->legacy,test,of_path_offset(test->tree,"/legacy"),&test->mem[6]);
	test_bind(&test->legacy_child,test,
		of_path_offset(test->tree,"/legacy/usb@21000000"),&test->mem[7]);
	test->legacy_child.parent=&test->legacy;
	test_bind(&test->vendor,test,of_path_offset(test->tree,"/vendor"),&test->mem[8]);
	test_bind(&test->vendor_child,test,
		of_path_offset(test->tree,"/vendor/usb@31000000"),&test->mem[10]);
	test->vendor_child.parent=&test->vendor;
	test_bind(&test->twice,test,of_path_offset(test->tree,"/twice"),&test->mem[11]);
	test_bind(&test->twice_child_a,test,of_path_offset(test->tree,"/twice/usb@41000000"),NULL);
	test_bind(&test->twice_child_b,test,of_path_offset(test->tree,"/twice/usb@42000000"),NULL);
	test_bind(&test->vendor_min,test,of_path_offset(test->tree,"/vendor-min"),&test->mem[12]);
	test_bind(&test->vendor_min_child,test,
		of_path_offset(test->tree,"/vendor-min/usb@51000000"),NULL);
	test->vendor_min_child.parent=&test->vendor_min;
	test_bind(&test->opt_irq,test,of_path_offset(test->tree,"/opt-irq"),
		&test->mem[13]);
	test_bind(&test->legacy_nores,test,of_path_offset(test->tree,
		"/legacy-nores"),NULL);
	test_bind(&test->legacy_nores_child,test,of_path_offset(test->tree,
		"/legacy-nores/usb@61000000"),NULL);
	test->legacy_nores_child.parent=&test->legacy_nores;
	test_bind(&test->sdm660,test,sdm660,&test->mem[9]);
	return 0;
}

static void test_parse_cases(dwc3_qcom_test*test){
	qcom_dwc3_binding binding;
	qcom_dwc3_node_kind kind;
	unsigned irq;
	check(test,test->flat.of.node>=0&&
		!qcom_dwc3_node_classify(test->tree,test->flat.of.node,&kind)&&
		kind==QCOM_DWC3_NODE_FLAT,"classify a flat root by its complete compatible list");
	check(test,test->sdm660.of.node>=0&&
		!qcom_dwc3_node_classify(test->tree,test->sdm660.of.node,&kind)&&
		kind==QCOM_DWC3_NODE_WRAPPER,
		"classify the SDM660 wrapper compatible as a wrapper");
	check(test,!qcom_dwc3_binding_parse(&test->flat,&binding)&&
		binding.layout==QCOM_DWC3_LAYOUT_FLAT&&
		binding.core.length==0xfc100U&&
		binding.qscratch.base==binding.core.base+QCOM_DWC3_QSCRATCH_OFFSET&&
		binding.controller_irq==irq_find_mapping(test->domain,3),
		"derive QSCRATCH and the named controller IRQ on a flat root");
	check(test,qcom_dwc3_binding_parse(&test->truncated,&binding)==ERANGE,
		"reject a truncated flat QSCRATCH window");
	check(test,qcom_dwc3_binding_parse(&test->overflow,&binding)==EOVERFLOW,
		"reject an overflowing flat window");
	check(test,qcom_dwc3_binding_parse(&test->no_irq,&binding)==ENOENT,
		"reject a controller without its mandatory IRQ");
	check(test,qcom_dwc3_binding_parse(&test->deferred,&binding)==EPROBE_DEFER,
		"return probe deferral for an unregistered interrupt domain");
	check(test,qcom_dwc3_binding_parse(&test->generic_child,&binding)==ENODEV,
		"leave a non-Qualcomm controller independent of its parent driver");
	check(test,!qcom_dwc3_node_classify(test->tree,test->duplicate.of.node,&kind)&&
		kind==QCOM_DWC3_NODE_FLAT,
		"prefer the Qualcomm glue on a flat node with the generic compatible");
	check(test,qcom_dwc3_node_classify(test->tree,test->twice.of.node,&kind)==EINVAL,
		"reject a wrapper with duplicate core children");
	check(test,!qcom_dwc3_binding_parse(&test->legacy,&binding)&&
		binding.layout==QCOM_DWC3_LAYOUT_LEGACY&&
		binding.qscratch.base==(uint8_t*)(uintn_t)test->legacy.res->base&&
		binding.qscratch.length==QCOM_DWC3_QSCRATCH_SIZE,
		"bind a legacy wrapper to its standalone QSCRATCH range");
	check(test,!qcom_dwc3_binding_parse(&test->legacy_child,&binding)&&
			binding.layout==QCOM_DWC3_LAYOUT_LEGACY&&
			binding.core.base==(uint8_t*)(uintn_t)test->legacy_child.res->base&&
			binding.core.length==test->legacy_child.res->length&&
		binding.qscratch.base==(uint8_t*)(uintn_t)test->legacy.res->base&&
		binding.controller_irq==irq_find_mapping(test->domain,8),
		"combine a legacy child core with the parent QSCRATCH and child IRQ");
	check(test,qcom_dwc3_binding_parse(&test->legacy_nores_child,&binding)==
		EPROBE_DEFER,
		"defer instead of rejecting a legacy child whose parent window is not published yet");
	check(test,!qcom_dwc3_binding_parse(&test->opt_irq,&binding)&&
		binding.controller_irq==irq_find_mapping(test->domain,20)&&
		binding.ports[0].dp_hs_irq<0&&!binding.ports[0].have_wake_irqs,
		"ignore an optional wake IRQ whose provider did not resolve");
	check(test,!qcom_dwc3_binding_parse(&test->vendor,&binding)&&
		binding.layout==QCOM_DWC3_LAYOUT_VENDOR&&
		binding.qscratch.base==(uint8_t*)(uintn_t)test->vendor.res->base+
			QCOM_DWC3_QSCRATCH_OFFSET&&
		binding.auxiliary.base==(uint8_t*)(uintn_t)test->mem[9].base,
		"derive vendor QSCRATCH from core_base and retain tcsr as auxiliary");
	check(test,!qcom_dwc3_binding_parse(&test->vendor_child,&binding)&&
		binding.core.base==(uint8_t*)(uintn_t)test->vendor_child.res->base&&
		binding.qscratch.base==(uint8_t*)(uintn_t)test->vendor.res->base+
			QCOM_DWC3_QSCRATCH_OFFSET&&
		binding.controller_irq==irq_find_mapping(test->domain,9),
		"combine a vendor child core with the parent QSCRATCH");
	check(test,!qcom_dwc3_binding_parse(&test->vendor_min,&binding)&&
		!binding.auxiliary.base,"allow a missing optional vendor auxiliary range");
	irq=binding.controller_irq;
	check(test,irq==irq_find_mapping(test->domain,12),
		"resolve a mandatory vendor child IRQ when the optional range is absent");
}

static void test_qscratch_cases(dwc3_qcom_test*test){
	static const qcom_dwc3_mmio_ops ops={.read=vbus_read,.write=vbus_write};
	uint32_t hs=0xa5000011U,ss=0x50000022U;
	qcom_dwc3_binding binding={0};
	dwc3_qcom_vbus_test vbus={0};
	binding.qscratch=(qcom_dwc3_window){.base=(uint8_t*)vbus.words,.length=sizeof(vbus.words)};
	binding.mmio=&ops;
	binding.mmio_context=&vbus;
	vbus.words[TEST_HS_PHY_CTRL/4]=hs;
	vbus.words[TEST_SS_PHY_CTRL/4]=ss;
	check(test,!qcom_dwc3_set_vbus_override(&binding,true)&&
		(vbus.words[TEST_HS_PHY_CTRL/4]&(TEST_VBUS_VALID|TEST_SESSION_SEL))==
			(TEST_VBUS_VALID|TEST_SESSION_SEL)&&
		(vbus.words[TEST_SS_PHY_CTRL/4]&TEST_LANE_POWER),
		"set both VBUS override fields while preserving unrelated bits");
	check(test,!qcom_dwc3_set_vbus_override(&binding,false)&&
		!(vbus.words[TEST_HS_PHY_CTRL/4]&(TEST_VBUS_VALID|TEST_SESSION_SEL))&&
		!(vbus.words[TEST_SS_PHY_CTRL/4]&TEST_LANE_POWER),
		"clear both VBUS override fields on the same binding");
	memzero(&vbus,sizeof(vbus));
	binding.vbus_override=false;
	binding.vbus_override_valid=false;
	vbus.words[TEST_HS_PHY_CTRL/4]=hs;
	vbus.words[TEST_SS_PHY_CTRL/4]=ss;
	vbus.fail_hs=true;
	check(test,qcom_dwc3_set_vbus_override(&binding,true)==EIO&&
		vbus.words[TEST_HS_PHY_CTRL/4]==hs&&
		vbus.words[TEST_SS_PHY_CTRL/4]==ss&&
		!binding.vbus_override_valid&&vbus.hs_writes==2&&vbus.ss_writes==2,
		"restore both old VBUS registers when the second write fails");
	memzero(&vbus,sizeof(vbus));
	binding.vbus_override=false;
	binding.vbus_override_valid=false;
	vbus.words[TEST_HS_PHY_CTRL/4]=hs;
	vbus.words[TEST_SS_PHY_CTRL/4]=ss;
	vbus.fail_ss=true;
	check(test,qcom_dwc3_set_vbus_override(&binding,true)==EIO&&
		vbus.words[TEST_HS_PHY_CTRL/4]==hs&&
		vbus.words[TEST_SS_PHY_CTRL/4]==ss&&vbus.hs_writes==0&&vbus.ss_writes==2,
		"restore the first VBUS register when its own write fails");
	memzero(&vbus,sizeof(vbus));
	binding.vbus_override=false;
	binding.vbus_override_valid=true;
	vbus.words[TEST_HS_PHY_CTRL/4]=hs;
	vbus.words[TEST_SS_PHY_CTRL/4]=ss;
	vbus.drop_vbus=true;
	check(test,qcom_dwc3_set_vbus_override(&binding,true)==EIO&&
		vbus.words[TEST_HS_PHY_CTRL/4]==hs&&
		vbus.words[TEST_SS_PHY_CTRL/4]==ss&&
		!binding.vbus_override_valid&&vbus.hs_writes==2&&vbus.ss_writes==2,
		"invalidate the VBUS cache after a rejected readback and restore both registers");
	memzero(&vbus,sizeof(vbus));
	vbus.words[TEST_GENERAL_CFG/4]=TEST_UTMI_CLK_DIS;
	check(test,!qcom_dwc3_select_utmi_clk(&binding)&&
		(vbus.words[TEST_GENERAL_CFG/4]&(TEST_UTMI_CLK_SEL|TEST_PHYSTATUS_SW))==
			(TEST_UTMI_CLK_SEL|TEST_PHYSTATUS_SW)&&
		!(vbus.words[TEST_GENERAL_CFG/4]&TEST_UTMI_CLK_DIS),
		"select the UTMI pipe clock through the shared QSCRATCH accessors");
}

static void test_wrapper_parent(dwc3_qcom_test*test){
	check(test,qcom_dwc3_child_of_wrapper(&test->legacy_child)&&
		qcom_dwc3_child_of_wrapper(&test->vendor_child)&&
		!qcom_dwc3_child_of_wrapper(NULL)&&
		!qcom_dwc3_child_of_wrapper(&test->legacy),
		"accept only a child whose device-tree parent is its wrapper");
	check(test,qcom_dwc3_legacy_set_vbus_override(&test->legacy_child,true)==
		EPROBE_DEFER,
		"defer the legacy VBUS override until the wrapper has data");
	test->legacy_child.parent=&test->vendor;
	check(test,!qcom_dwc3_child_of_wrapper(&test->legacy_child)&&
		qcom_dwc3_legacy_set_vbus_override(&test->legacy_child,true)==ENODEV,
		"reject a stale child-parent pair instead of programming another wrapper");
	test->legacy_child.parent=&test->legacy;
}

static int test_eud_probe(device*dev){
	return qcom_eud_init_detach(dev->data);
}

static int test_eud_remove(device*dev){
	(void)dev;
	return 0;
}

static const driver test_eud_driver={
	.id="dwc3-eud-test",.name="DWC3 EUD dependency fixture",.type=DRIVER_GENERIC,
	.data_size=0x101cU,.probe=test_eud_probe,.remove=test_eud_remove,
};

static void test_eud_dependency(dwc3_qcom_test*test){
	fdt tree;
	uint8_t*blob=zalloc(1024);
	device*consumer=NULL,*supplier=NULL;
	device_mem mem={0};
	const driver*drv=driver_find_by_id("qcom-dwc3");
	bool registered=false;
	int eud,usb,child;
	if(!blob||!drv)goto fail;
	tree=blob;
	if(fdt_create_empty_tree(tree,1024))goto fail;
	eud=fdt_add_subnode(tree,0,"eud");
	if(eud<0||fdt_setprop_string(tree,eud,"compatible","qcom,msm-eud")||
		fdt_setprop_u32(tree,eud,"phandle",1))goto fail;
	usb=fdt_add_subnode(tree,0,"usb");
	if(usb<0||fdt_setprop_string(tree,usb,"compatible","qcom,dwc-usb3-msm")||
		fdt_setprop_u32(tree,usb,"extcon",1))goto fail;
	child=fdt_add_subnode(tree,usb,"dwc3");
	if(child<0||fdt_setprop_string(tree,child,"compatible","snps,dwc3"))goto fail;
	consumer=device_create_by_driver(drv);
	supplier=device_create_by_driver(&test_eud_driver);
	if(!consumer||!supplier)goto fail;
	strlcpy(consumer->id,"dwc3-eud-consumer",sizeof(consumer->id));
	strlcpy(supplier->id,"dwc3-eud-supplier",sizeof(supplier->id));
	consumer->of=(of_node){.fdt=&tree,.node=of_path_offset(tree,"/usb")};
	consumer->res=&mem;
	supplier->of=(of_node){.fdt=&tree,.node=of_path_offset(tree,"/eud")};
	mmio_write32((uint8_t*)supplier->data+0x1018U,1);
	check(test,drv->probe(consumer)==EPROBE_DEFER&&
		mmio_read32((uint8_t*)supplier->data+0x1018U)==1,
		"defer the real USB probe before resource power-up when EUD has not appeared");
	if(device_register(drv_system,supplier))goto fail;
	registered=true;
	check(test,drv->probe(consumer)==EPROBE_DEFER,
		"keep USB deferred while the EUD supplier is registered but unprobed");
	check(test,!driver_call_probe(supplier)&&supplier->status==DEVICE_STARTED&&
		!mmio_read32((uint8_t*)supplier->data+0x1018U),
		"probe EUD after the USB consumer and clear inherited attach state");
	check(test,drv->probe(consumer)==ENODEV,
		"reach resource validation only after the EUD handoff completes");
	goto out;
fail:
	check(test,false,"prepare the reversed EUD and USB probe-order fixture");
out:
	if(consumer){free(consumer->data);free(consumer);}
	if(supplier){
		if(registered&&device_unregister(supplier)){
			check(test,false,"unregister the EUD ordering fixture");
			return;
		}
		free(supplier->data);free(supplier);
	}
	free(blob);
}

typedef struct dwc3_core_clock_fake{
	uint64_t rate;
	uint64_t rate_at_enable;
	unsigned set_rates;
}dwc3_core_clock_fake;

static uint64_t core_clock_recalc(clk_hw*hw,uint64_t parent_rate){
	dwc3_core_clock_fake*fake=hw->private;
	(void)parent_rate;
	return fake->rate;
}

static int core_clock_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	dwc3_core_clock_fake*fake=hw->private;
	(void)parent_rate;
	fake->rate=rate;
	fake->set_rates++;
	return 0;
}

static int64_t core_clock_round(clk_hw*hw,uint64_t rate,uint64_t*parent_rate){
	(void)hw;
	(void)parent_rate;
	return (int64_t)rate;
}

static int core_clock_enable(clk_hw*hw){
	dwc3_core_clock_fake*fake=hw->private;
	fake->rate_at_enable=fake->rate;
	return 0;
}

static void core_clock_disable(clk_hw*hw){
	(void)hw;
}

static const clk_ops core_clock_ops={
	.enable=core_clock_enable,.disable=core_clock_disable,.recalc_rate=core_clock_recalc,
	.round_rate=core_clock_round,.set_rate=core_clock_set_rate,
};

static int core_clock_consumer(fdt tree,const char*name,const char*clock_name,uint32_t rate,bool variants){
	fdt32_t cells[]={cpu_to_fdt32(1),0};
	int node=fdt_add_subnode(tree,0,name);
	if(node<0||fdt_setprop(tree,node,"clocks",cells,sizeof(cells))||
	   fdt_setprop_string(tree,node,"clock-names",clock_name))return -1;
	if(rate&&fdt_setprop_u32(tree,node,"qcom,core-clk-rate",rate))return -1;
	if(variants&&(fdt_setprop_u32(tree,node,"qcom,core-clk-rate-hs",66666667U)||
	   fdt_setprop_u32(tree,node,"qcom,core-clk-rate-disconnected",133333333U)))return -1;
	return node;
}

/* The downstream core clock rate is set before the clock is enabled, per state. */
static void test_core_clock(dwc3_qcom_test*test){
	uint8_t*blob=zalloc(2048);
	fdt tree=blob;
	dwc3_core_clock_fake fake={.rate=19200000U};
	clk_hw hw={.name="dwc3-test-core-clk",.ops=&core_clock_ops,.private=&fake};
	clk_hw*slot=&hw;
	clk_provider provider={.clocks=&slot,.num_clocks=1,.clock_cells=1};
	device supplier={.status=DEVICE_STARTED};
	device consumer={.status=DEVICE_STARTED};
	qcom_dwc3_core_clock core={0};
	clk*handle=NULL;
	bool hw_registered=false;
	int provider_node,full,plain,upstream,r;
	if(!blob||fdt_create_empty_tree(tree,2048))goto fail;
	provider_node=fdt_add_subnode(tree,0,"gcc");
	if(provider_node<0||fdt_setprop_u32(tree,provider_node,"phandle",1)||
	   fdt_setprop_u32(tree,provider_node,"#clock-cells",1))goto fail;
	full=core_clock_consumer(tree,"usb-full","core_clk",200000000U,true);
	plain=core_clock_consumer(tree,"usb-plain","core_clk",0,false);
	upstream=core_clock_consumer(tree,"usb-upstream","core",150000000U,false);
	if(full<0||plain<0||upstream<0)goto fail;
	/* A new subnode goes before its siblings, so look every node up again. */
	provider_node=fdt_path_offset(tree,"/gcc");
	full=fdt_path_offset(tree,"/usb-full");
	plain=fdt_path_offset(tree,"/usb-plain");
	upstream=fdt_path_offset(tree,"/usb-upstream");
	strlcpy(supplier.id,"dwc3-test-gcc",sizeof(supplier.id));
	provider.dev=&supplier;
	provider.of_fdt=tree;
	provider.of_node=provider_node;
	provider.of_node_valid=true;
	if(clk_hw_register(&hw))goto fail;
	hw_registered=true;
	if(clk_provider_register(&provider))goto fail;
	consumer.of=(of_node){.fdt=&tree,.node=full};
	r=qcom_dwc3_core_clock_prepare(&consumer,&core,QCOM_DWC3_CORE_CONNECTED);
	if(r)
		log_error("core clock preparation: %s",strerror(r));
	check(test,!r&&core.clock&&fake.rate==200000000U,"set the core clock from qcom,core-clk-rate");
	handle=clk_get_index(&consumer,0);
	check(test,handle&&!clk_prepare_enable(handle)&&fake.rate_at_enable==200000000U,
		"run the core clock at the DT rate from its first enable");
	check(test,!qcom_dwc3_core_clock_state(&core,QCOM_DWC3_CORE_DISCONNECTED)&&fake.rate==133333333U,
		"apply qcom,core-clk-rate-disconnected while disconnected");
	check(test,!qcom_dwc3_core_clock_state(&core,QCOM_DWC3_CORE_HIGH_SPEED)&&fake.rate==66666667U,
		"apply qcom,core-clk-rate-hs for a high-speed-only host");
	check(test,!qcom_dwc3_core_clock_state(&core,QCOM_DWC3_CORE_CONNECTED)&&fake.rate==200000000U,
		"return to qcom,core-clk-rate when connected");
	check(test,qcom_dwc3_probe_core_state(true,false)==QCOM_DWC3_CORE_DISCONNECTED&&
		qcom_dwc3_probe_core_state(false,true)==QCOM_DWC3_CORE_HIGH_SPEED&&
		qcom_dwc3_probe_core_state(false,false)==QCOM_DWC3_CORE_CONNECTED,
		"start a device at qcom,core-clk-rate-disconnected until its link connects");
	if(handle){
		clk_disable_unprepare(handle);
		clk_put(handle);
		handle=NULL;
	}
	qcom_dwc3_core_clock_release(&core);
	fake.rate=19200000U;
	fake.set_rates=0;
	consumer.of=(of_node){.fdt=&tree,.node=plain};
	check(test,!qcom_dwc3_core_clock_prepare(&consumer,&core,QCOM_DWC3_CORE_CONNECTED)&&
		!core.clock&&!qcom_dwc3_core_clock_state(&core,QCOM_DWC3_CORE_DISCONNECTED)&&
		!fake.set_rates,"leave a core clock without qcom,core-clk-rate as it was");
	consumer.of=(of_node){.fdt=&tree,.node=upstream};
	check(test,!qcom_dwc3_core_clock_prepare(&consumer,&core,QCOM_DWC3_CORE_CONNECTED)&&
		fake.rate==150000000U&&!qcom_dwc3_core_clock_state(&core,QCOM_DWC3_CORE_DISCONNECTED)&&
		fake.rate==150000000U,"use the core rate for every state when only qcom,core-clk-rate is given");
	qcom_dwc3_core_clock_release(&core);
	check(test,qcom_dwc3_legacy_core_clock_state(&consumer,QCOM_DWC3_CORE_CONNECTED)==ENODEV,
		"ignore the link state of a core that has no wrapper");
	goto out;
fail:
	check(test,false,"prepare the DWC3 core clock fixture");
out:
	if(handle){
		clk_disable_unprepare(handle);
		clk_put(handle);
	}
	qcom_dwc3_core_clock_release(&core);
	if(provider.registered&&clk_provider_unregister(&provider))
		check(test,false,"unregister the DWC3 core clock provider");
	if(hw_registered&&clk_hw_unregister(&hw))
		check(test,false,"unregister the DWC3 core clock");
	free(blob);
}

typedef struct dwc3_legacy_host_case{
	const char*name;
	const char*speed;
	uint64_t host_rate;
}dwc3_legacy_host_case;

/* A legacy child is bound as a Qualcomm controller too: its role changes still move the wrapper's core clock. */
static void test_legacy_host_core_clock(dwc3_qcom_test*test){
	static const dwc3_legacy_host_case cases[]={
		{"usb-hs","high-speed",66666667U},
		{"usb-wireless","wireless",66666667U},
		{"usb-ss","super-speed",200000000U},
		{"usb-any",NULL,200000000U},
	};
	const driver*drv=driver_find_by_id("qcom-dwc3");
	uint8_t*blob=zalloc(4096);
	fdt tree=blob;
	dwc3_core_clock_fake fake={.rate=19200000U};
	clk_hw hw={.name="dwc3-test-host-core-clk",.ops=&core_clock_ops,.private=&fake};
	clk_hw*slot=&hw;
	clk_provider provider={.clocks=&slot,.num_clocks=1,.clock_cells=1};
	device supplier={.status=DEVICE_STARTED};
	device wrapper={.status=DEVICE_STARTED},child={.status=DEVICE_STARTED};
	dwc3_host*host=zalloc(sizeof(*host));
	bool hw_registered=false;
	int node;
	if(!blob||!host||!drv||fdt_create_empty_tree(tree,4096))goto fail;
	node=fdt_add_subnode(tree,0,"gcc");
	if(node<0||fdt_setprop_u32(tree,node,"phandle",1)||fdt_setprop_u32(tree,node,"#clock-cells",1))goto fail;
	for(unsigned i=0;i<ARRAY_SIZE(cases);i++){
		int usb=core_clock_consumer(tree,cases[i].name,"core_clk",200000000U,true);
		if(usb<0||fdt_setprop_string(tree,usb,"compatible","qcom,dwc-usb3-msm"))goto fail;
		node=fdt_add_subnode(tree,usb,"usb@1000");
		if(node<0||fdt_setprop_string(tree,node,"compatible","snps,dwc3"))goto fail;
		if(cases[i].speed&&fdt_setprop_string(tree,node,"maximum-speed",cases[i].speed))goto fail;
	}
	/* A new subnode goes before its siblings, so every node is looked up again by path. */
	strlcpy(supplier.id,"dwc3-test-host-gcc",sizeof(supplier.id));
	provider.dev=&supplier;
	provider.of_fdt=tree;
	provider.of_node=fdt_path_offset(tree,"/gcc");
	provider.of_node_valid=true;
	if(clk_hw_register(&hw))goto fail;
	hw_registered=true;
	if(clk_provider_register(&provider))goto fail;
	if(!(wrapper.data=zalloc(drv->data_size)))goto fail;
	for(unsigned i=0;i<ARRAY_SIZE(cases);i++){
		char path[40];
		qcom_dwc3_core_clock*core=qcom_dwc3_wrapper_core_clock(&wrapper);
		snprintf(path,sizeof(path),"/%s",cases[i].name);
		wrapper.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,path)};
		snprintf(path,sizeof(path),"/%s/usb@1000",cases[i].name);
		child.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,path)};
		child.parent=&wrapper;
		host->dev=&child;
		host->qcom=true;
		fake.rate=19200000U;
		check(test,wrapper.of.node>=0&&child.of.node>=0&&qcom_dwc3_child_of_wrapper(&child)&&
			!qcom_dwc3_core_clock_prepare(&wrapper,core,QCOM_DWC3_CORE_DISCONNECTED)&&fake.rate==133333333U,
			"start a legacy device at the disconnected core clock rate");
		dwc3_host_core_clock(host,USB_ROLE_HOST);
		check(test,fake.rate==cases[i].host_rate,"move a legacy child's wrapper clock to the host rate of its speed");
		dwc3_host_core_clock(host,USB_ROLE_DEVICE);
		check(test,fake.rate==200000000U,"return the wrapper clock to the connected rate in the device role");
		qcom_dwc3_core_clock_release(core);
	}
	goto out;
fail:
	check(test,false,"prepare the legacy host core clock fixture");
out:
	if(wrapper.data)
		qcom_dwc3_core_clock_release(qcom_dwc3_wrapper_core_clock(&wrapper));
	if(provider.registered&&clk_provider_unregister(&provider))
		check(test,false,"unregister the legacy host core clock provider");
	if(hw_registered&&clk_hw_unregister(&hw))
		check(test,false,"unregister the legacy host core clock");
	free(wrapper.data);
	free(host);
	free(blob);
}

static int dwc3_qcom_selftest(void){
	static bool ran;
	static int result;
	dwc3_qcom_test*test;
	int cleanup;
	if(ran)return result;
	ran=true;
	if(!(test=zalloc(sizeof(*test)))){
		result=ENOMEM;
		return result;
	}
	if((result=test_fixture(test))!=0)goto out;
	test->mem[0]=(device_mem){.base=0x10000000,.length=0xfc100};
	test->mem[1]=(device_mem){.base=0x11000000,.length=0x400};
	test->mem[2]=(device_mem){.base=UINTN_MAX-0x100,.length=0x1000};
	test->mem[3]=(device_mem){.base=0x12000000,.length=0xfc100};
	test->mem[4]=(device_mem){.base=0x13000000,.length=0xfc100};
	test->mem[5]=(device_mem){.base=0x14000000,.length=0xfc100};
	test->mem[6]=(device_mem){.base=0x20000000,.length=0x400};
	test->mem[7]=(device_mem){.base=0x21000000,.length=0xd93c};
	test->mem[8]=(device_mem){.base=0x30000000,.length=0x100000};
	test->mem[9]=(device_mem){.base=0x34000000,.length=4};
	test->mem[10]=(device_mem){.base=0x31000000,.length=0xd93c};
	test->mem[11]=(device_mem){.base=0x40000000,.length=0x400};
	test->mem[12]=(device_mem){.base=0x50000000,.length=0x100000};
	test->mem[13]=(device_mem){.base=0x60000000,.length=0xfc100};
	test->mem[8].next=&test->mem[9];
	test_parse_cases(test);
	test_qscratch_cases(test);
	test_wrapper_parent(test);
	test_eud_dependency(test);
	test_core_clock(test);
	test_legacy_host_core_clock(test);
	log_info("=== Qualcomm DWC3 resource self test: %u passed, %u failed ===",
		test->passed,test->failed);
	result=test->failed?EIO:0;
out:
	if(test->domain){
		cleanup=irq_domain_dispose_mappings(test->domain);
		if(!cleanup)cleanup=irq_domain_remove(test->domain);
		if(!result&&cleanup)result=cleanup;
	}
	free(test);
	return result;
}

REGISTER_DRIVER_SELFTEST(dwc3_qcom,"dwc3-qcom","Qualcomm DWC3 resource and QSCRATCH self test",
	dwc3_qcom_selftest,SELFTEST_DEFAULT);
