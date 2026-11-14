// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "dwc3-qcom-multiport-test"
#include"../../drivers/usb/dwc3/dwc3-qcom.h"
#include"../../drivers/usb/dwc3/dwc3-host/dwc3-host.h"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

#define TEST_PHY_NAMES_MAX 16U
#define TEST_IRQ_NAMES_MAX 24U
#define TEST_IRQ_CELLS_MAX 64U
#define TEST_L2_WORDS       256U

typedef struct dwc3_qcom_multiport_test{
	fdt tree;
	uint8_t blob[8192];
	irq_chip chip;
	irq_domain*domain;
	uint32_t l2[TEST_L2_WORDS];
	unsigned passed,failed;
}dwc3_qcom_multiport_test;

static void check(dwc3_qcom_multiport_test*test,bool ok,const char*message){
	if(ok)test->passed++;
	else{
		test->failed++;
		log_error("FAIL: %s",message);
	}
}

static int set_names(
	fdt tree,int node,const char*property,const char*const*names,unsigned count
){
	char buffer[512];
	size_t used=0;
	if(!names||!count||count>TEST_PHY_NAMES_MAX)return EINVAL;
	for(unsigned i=0;i<count;i++){
		size_t length=strlen(names[i])+1U;
		if(used+length>sizeof(buffer))return E2BIG;
		memcpy(buffer+used,names[i],length);
		used+=length;
	}
	return fdt_setprop(tree,node,property,buffer,(int)used);
}

static int set_irqs(
	fdt tree,int node,const unsigned*hwirqs,unsigned count,uint32_t provider
){
	uint32_t cells[TEST_IRQ_CELLS_MAX];
	if(!hwirqs||!count||count*2U>ARRAY_SIZE(cells))return EINVAL;
	for(unsigned i=0;i<count;i++){
		cells[i*2U]=cpu_to_fdt32(provider);
		cells[i*2U+1U]=cpu_to_fdt32(hwirqs[i]);
	}
	return fdt_setprop(tree,node,"interrupts-extended",cells,
		(int)(count*2U*sizeof(*cells)));
}

static int add_node(
	dwc3_qcom_multiport_test*test,const char*name,
	const char*const*irq_names,const unsigned*hwirqs,unsigned irq_count,
	const char*const*phy_names,unsigned phy_count
){
	int node=fdt_add_subnode(test->tree,0,name);
	if(node<0)return node;
	if(fdt_setprop_string(test->tree,node,"compatible","qcom,snps-dwc3"))return EIO;
	if(irq_names&&irq_count&&
	   (set_names(test->tree,node,"interrupt-names",irq_names,irq_count)||
	    set_irqs(test->tree,node,hwirqs,irq_count,1)))return EIO;
	if(phy_names&&phy_count&&
	   set_names(test->tree,node,"phy-names",phy_names,phy_count))return EIO;
	return node;
}

static int test_fixture(dwc3_qcom_multiport_test*test){
	static const char*const mp4_irqs[]={
		"dp_hs_phy_1","dm_hs_phy_1","dp_hs_phy_2","dm_hs_phy_2",
		"dp_hs_phy_3","dm_hs_phy_3","dp_hs_phy_4","dm_hs_phy_4",
		"ss_phy_1","ss_phy_2","qusb2_phy_3",
	};
	static const unsigned mp4_hwirqs[]={
		100,101,102,103,104,105,106,107,108,109,110,
	};
	static const char*const mp4_phys[]={
		"usb2-0","usb3-0","usb2-1","usb3-1","usb2-2","usb2-3",
	};
	static const char*const mp2_irqs[]={
		"ss_phy_1","dm_hs_phy_2","dp_hs_phy_2",
		"dm_hs_phy_1","ss_phy_2","dp_hs_phy_1",
	};
	static const unsigned mp2_hwirqs[]={120,123,122,121,124,119};
	static const char*const mp2_phys[]={"usb2-0","usb3-0","usb2-1","usb3-1"};
	static const char*const hs2_irqs[]={
		"dp_hs_phy_1","dm_hs_phy_1","dp_hs_phy_2","dm_hs_phy_2",
	};
	static const unsigned hs2_hwirqs[]={130,131,132,133};
	static const char*const hs2_phys[]={"usb2-0","usb2-1"};
	static const char*const single_irqs[]={
		"qusb2_phy","ss_phy_irq","dm_hs_phy_irq","dp_hs_phy_irq",
	};
	static const unsigned single_hwirqs[]={143,142,141,140};
	static const char*const single_phys[]={"usb2-phy","usb3-phy"};
	static const char*const hole_irqs[]={
		"dp_hs_phy_1","dm_hs_phy_1","dp_hs_phy_3","dm_hs_phy_3",
	};
	static const unsigned hole_hwirqs[]={150,151,152,153};
	static const char*const gap_irqs[]={
		"dp_hs_phy_1","dm_hs_phy_1","dp_hs_phy_2","dm_hs_phy_2",
		"dp_hs_phy_3","dm_hs_phy_3","ss_phy_1","ss_phy_3",
	};
	static const unsigned gap_hwirqs[]={160,161,162,163,164,165,166,167};
	static const char*const gap_phys[]={"usb2-0","usb3-0","usb2-1","usb2-2"};
	static const char*const dup_irqs[]={"dp_hs_phy_1","dp_hs_phy_1"};
	static const unsigned dup_hwirqs[]={170,171};
	static const char*const late_irqs[]={
		"dp_hs_phy_1","dm_hs_phy_1","qusb2_phy_1",
	};
	static const unsigned late_hwirqs[]={180,181,182};
	static const char*const qhole_irqs[]={
		"dp_hs_phy_1","dm_hs_phy_1","dp_hs_phy_2","dm_hs_phy_2",
		"qusb2_phy_3",
	};
	static const unsigned qhole_hwirqs[]={200,201,202,203,204};
	static const char*const badphy[]={"usb2-1"};
	static const char*const overphys[]={"usb2-0","usb3-0","usb2-1","usb3-1",
		"usb2-2","usb3-2","usb2-3"};
	static const char*const over_irqs[]={
		"dp_hs_phy_1","dm_hs_phy_1","dp_hs_phy_2","dm_hs_phy_2",
		"dp_hs_phy_3","dm_hs_phy_3","dp_hs_phy_4","dm_hs_phy_4",
		"ss_phy_1","ss_phy_2",
	};
	static const unsigned over_hwirqs[]={190,191,192,193,194,195,196,197,198,199};
	static const char*const wrap_irqs[]={
		"dwc_usb3","dp_hs_phy_1","dm_hs_phy_1","dp_hs_phy_2",
		"dm_hs_phy_2","ss_phy_1","ss_phy_2",
	};
	static const unsigned wrap_hwirqs[]={10,20,21,22,23,24,25};
	static const char*const wrap_phys[]={"usb2-0","usb3-0","usb2-1","usb3-1"};
	int intc,late,node,usb;
	unsigned wrap_child_irq[]={30};
	test->tree=test->blob;
	if(fdt_create_empty_tree(test->blob,sizeof(test->blob)))return EIO;
	intc=fdt_add_subnode(test->tree,0,"intc");
	if(intc<0||fdt_setprop_u32(test->tree,intc,"#interrupt-cells",1)||
	   fdt_setprop_u32(test->tree,intc,"phandle",1))return EIO;
	late=fdt_add_subnode(test->tree,0,"intc-late");
	if(late<0||fdt_setprop_u32(test->tree,late,"#interrupt-cells",1)||
	   fdt_setprop_u32(test->tree,late,"phandle",2))return EIO;
	if(add_node(test,"mp4",mp4_irqs,mp4_hwirqs,ARRAY_SIZE(mp4_irqs),
		mp4_phys,ARRAY_SIZE(mp4_phys))<0)return EIO;
	if(add_node(test,"mp2",mp2_irqs,mp2_hwirqs,ARRAY_SIZE(mp2_irqs),
		mp2_phys,ARRAY_SIZE(mp2_phys))<0)return EIO;
	if(add_node(test,"hs2",hs2_irqs,hs2_hwirqs,ARRAY_SIZE(hs2_irqs),
		hs2_phys,ARRAY_SIZE(hs2_phys))<0)return EIO;
	if(add_node(test,"single",single_irqs,single_hwirqs,ARRAY_SIZE(single_irqs),
		single_phys,ARRAY_SIZE(single_phys))<0)return EIO;
	if(add_node(test,"hole",hole_irqs,hole_hwirqs,ARRAY_SIZE(hole_irqs),
		NULL,0)<0)return EIO;
	if(add_node(test,"gap",gap_irqs,gap_hwirqs,ARRAY_SIZE(gap_irqs),
		gap_phys,ARRAY_SIZE(gap_phys))<0)return EIO;
	if(add_node(test,"duplicate",dup_irqs,dup_hwirqs,ARRAY_SIZE(dup_irqs),
		NULL,0)<0)return EIO;
	if(add_node(test,"badphy",NULL,NULL,0,badphy,ARRAY_SIZE(badphy))<0)return EIO;
	if(add_node(test,"over",over_irqs,over_hwirqs,ARRAY_SIZE(over_irqs),
		overphys,ARRAY_SIZE(overphys))<0)return EIO;
	if(add_node(test,"optional",NULL,NULL,0,mp2_phys,ARRAY_SIZE(mp2_phys))<0)return EIO;
	node=fdt_add_subnode(test->tree,0,"mixed");
	if(node<0||fdt_setprop_string(test->tree,node,"compatible","qcom,snps-dwc3")||
	   set_names(test->tree,node,"interrupt-names",single_irqs+3,1)||
	   set_irqs(test->tree,node,single_hwirqs+3,1,1)||
	   set_names(test->tree,node,"phy-names",mp2_phys,
		ARRAY_SIZE(mp2_phys)))return EIO;
	if(add_node(test,"deferred",late_irqs,late_hwirqs,ARRAY_SIZE(late_irqs),
		NULL,0)<0)return EIO;
	if(add_node(test,"qhole",qhole_irqs,qhole_hwirqs,ARRAY_SIZE(qhole_irqs),
		mp2_phys,ARRAY_SIZE(mp2_phys))<0)return EIO;
	node=of_path_offset(test->tree,"/deferred");
	if(node<0||set_irqs(test->tree,node,late_hwirqs,1,2))return EIO;
	node=fdt_add_subnode(test->tree,0,"wrap");
	if(node<0||fdt_setprop_string(test->tree,node,"compatible",
		"qcom,sdm845-dwc3\0qcom,dwc3")||
	   set_names(test->tree,node,"interrupt-names",wrap_irqs,
		ARRAY_SIZE(wrap_irqs))||
	   set_irqs(test->tree,node,wrap_hwirqs,ARRAY_SIZE(wrap_hwirqs),1))
		return EIO;
	if(fdt_add_subnode(test->tree,node,"usb@0")<0)return EIO;
	usb=of_path_offset(test->tree,"/wrap/usb@0");
	if(usb<0||
	   fdt_setprop_string(test->tree,usb,"compatible","snps,dwc3")||
	   set_names(test->tree,usb,"phy-names",wrap_phys,
		ARRAY_SIZE(wrap_phys))||
	   set_irqs(test->tree,usb,wrap_child_irq,1,1))return EIO;
	intc=of_path_offset(test->tree,"/intc");
	if(intc<0)return intc;
	test->chip=(irq_chip){.name="dwc3-qcom-multiport-test"};
	test->domain=irq_domain_create("dwc3-qcom-multiport-test",test->tree,intc,256,
		&test->chip,NULL,test,NULL,0);
	if(!test->domain)return errno?:ENOMEM;
	check(test,test->domain->fdt==test->tree&&test->domain->node==intc&&
		irq_domain_find(test->tree,intc)==test->domain,
		"publish the synthetic interrupt domain for the fixture tree");
	return 0;
}

static int parse_path(dwc3_qcom_multiport_test*test,const char*path,
	qcom_dwc3_binding*binding
){
	int node=of_path_offset(test->tree,path);
	int r;
	if(node<0)return node;
	r=qcom_dwc3_ports_parse(test->tree,node,node,binding);
	if(r)log_error("%s parse failed: %s",path,strerror(r));
	return r;
}

static void test_port_metadata(dwc3_qcom_multiport_test*test){
	qcom_dwc3_binding binding;
	unsigned irqs[4];
	irq_type types[4];
	unsigned count;
	int r;
	check(test,!parse_path(test,"/mp4",&binding)&&
		binding.multiport&&binding.port_count==4&&
		binding.usb2_count==4&&binding.usb3_count==2,
		"distinguish four USB2 ports with only two SuperSpeed companions");
	check(test,!parse_path(test,"/mp2",&binding)&&
		binding.multiport&&binding.port_count==2&&
		binding.usb2_count==2&&binding.usb3_count==2,
		"distinguish two USB2 ports with two SuperSpeed companions");
	check(test,!parse_path(test,"/hs2",&binding)&&binding.port_count==2&&
		binding.usb2_count==2&&!binding.usb3_count&&
		binding.ports[0].have_wake_irqs&&
		binding.ports[0].usb3_phy<0&&binding.ports[0].ss_irq<0&&
		binding.ports[1].usb3_phy<0&&binding.ports[1].ss_irq<0,
		"accept a two-port HS-only topology with only DP/DM IRQs");
	check(test,!parse_path(test,"/single",&binding)&&binding.port_count==1&&
		binding.usb2_count==1&&binding.usb3_count==1&&
		binding.ports[0].usb2_phy==0&&binding.ports[0].usb3_phy==1,
		"associate legacy single-port PHY names without multiport numbering");
	check(test,!parse_path(test,"/optional",&binding)&&
		binding.port_count==2&&binding.multiport&&
		binding.ports[0].dp_hs_irq<0&&binding.ports[1].ss_irq<0,
		"derive port population from PHYs when wake IRQs are absent");
	check(test,parse_path(test,"/hole",&binding)==EINVAL,
		"reject a hole in the numbered port IRQ sequence");
	check(test,parse_path(test,"/gap",&binding)==EINVAL,
		"reject a SuperSpeed IRQ beyond the populated port prefix");
	check(test,parse_path(test,"/duplicate",&binding)==EINVAL,
		"reject a duplicate port wake IRQ name");
	check(test,parse_path(test,"/qhole",&binding)==EINVAL,
		"reject a qusb2_phy IRQ beyond the populated port prefix");
	check(test,parse_path(test,"/badphy",&binding)==EINVAL,
		"reject a non-contiguous indexed PHY population");
	check(test,parse_path(test,"/over",&binding)==EINVAL,
		"reject mismatched SuperSpeed IRQ and USB3 PHY counts");
	check(test,parse_path(test,"/mixed",&binding)==EINVAL,
		"reject mixed single-controller IRQs and multiport PHYs");
	r=parse_path(test,"/deferred",&binding);
	check(test,!r&&binding.port_count==1&&
		binding.ports[0].dp_hs_irq<0&&binding.ports[0].dm_hs_irq<0&&
		binding.ports[0].qusb2_irq<0&&
		!binding.ports[0].have_wake_irqs,
		"treat an unresolved optional wake IRQ provider as absent");
	r=parse_path(test,"/mp4",&binding);
	check(test,!r&&binding.ports[0].dp_hs_irq==
		(int)irq_find_mapping(test->domain,100)&&
		binding.ports[0].dm_hs_irq==(int)irq_find_mapping(test->domain,101)&&
		binding.ports[1].ss_irq==(int)irq_find_mapping(test->domain,109)&&
		binding.ports[2].ss_irq<0&&binding.ports[3].ss_irq<0,
		"map per-port IRQ names and leave HS-only ports without an SS IRQ");
	check(test,!r&&binding.ports[0].usb2_phy==0&&binding.ports[0].usb3_phy==1&&
		binding.ports[1].usb2_phy==2&&binding.ports[1].usb3_phy==3&&
		binding.ports[2].usb2_phy==4&&binding.ports[3].usb2_phy==5,
		"associate each numbered USB2/USB3 PHY with its port");
	check(test,!r&&binding.ports[2].qusb2_irq==
		(int)irq_find_mapping(test->domain,110)&&
		binding.ports[0].qusb2_irq<0,
		"associate a numbered multiport qusb2_phy wake IRQ with its port");
	check(test,!r&&binding.ports[0].speed==USB_SPEED_UNKNOWN&&
		binding.ports[0].state==QCOM_DWC3_PORT_UNKNOWN,
		"initialize runtime port speed and state before enumeration");
	check(test,!r&&!qcom_dwc3_port_wake_irqs(&binding.ports[0],irqs,types,&count)&&
		count==2&&irqs[0]==(unsigned)binding.ports[0].dp_hs_irq&&
		types[0]==IRQ_TYPE_EDGE_RISING&&
		irqs[1]==(unsigned)binding.ports[0].dm_hs_irq&&
		types[1]==IRQ_TYPE_EDGE_RISING,
		"detect a disconnected-port attach through both DP and DM rising edges");
	binding.ports[0].speed=USB_SPEED_LOW;
	check(test,!qcom_dwc3_port_wake_irqs(&binding.ports[0],irqs,types,&count)&&
		count==1&&irqs[0]==(unsigned)binding.ports[0].dm_hs_irq&&
		types[0]==IRQ_TYPE_EDGE_FALLING,
		"select the DM falling edge for a low-speed device");
	binding.ports[0].speed=USB_SPEED_HIGH;
	check(test,!qcom_dwc3_port_wake_irqs(&binding.ports[0],irqs,types,&count)&&
		count==1&&irqs[0]==(unsigned)binding.ports[0].dp_hs_irq&&
		types[0]==IRQ_TYPE_EDGE_FALLING,
		"select the DP falling edge for a high-speed device");
	binding.ports[0].speed=USB_SPEED_FULL;
	check(test,!qcom_dwc3_port_wake_irqs(&binding.ports[0],irqs,types,&count)&&
		count==1&&types[0]==IRQ_TYPE_EDGE_FALLING,
		"select the DP falling edge for a full-speed device");
	check(test,!qcom_dwc3_port_wake_irqs(&binding.ports[2],irqs,types,&count)&&
		count==3&&irqs[0]==(unsigned)binding.ports[2].qusb2_irq&&
		types[0]==IRQ_TYPE_NONE&&irqs[1]==(unsigned)binding.ports[2].dp_hs_irq&&
		irqs[2]==(unsigned)binding.ports[2].dm_hs_irq,
		"keep the qusb2_phy wake IRQ alongside the DP/DM attach edges");
	r=parse_path(test,"/single",&binding);
	check(test,!r&&binding.ports[0].qusb2_irq>=0&&
		!qcom_dwc3_port_wake_irqs(&binding.ports[0],irqs,types,&count)&&
		count==3&&types[0]==IRQ_TYPE_NONE,
		"return the legacy single-port qusb2_phy wake IRQ first");
}

static uint32_t l2_read(void*context,uint32_t offset){
	dwc3_qcom_multiport_test*test=context;
	if(offset>=sizeof(test->l2))return 0;
	return test->l2[offset/sizeof(uint32_t)];
}

static void test_port_registers(dwc3_qcom_multiport_test*test){
	static const qcom_dwc3_mmio_ops ops={.read=l2_read};
	const qcom_dwc3_power_events*events;
	qcom_dwc3_binding binding={0};
	bool in_l2,out_l2;
	events=qcom_dwc3_power_events_get(QCOM_DWC3_LAYOUT_LEGACY);
	check(test,events&&events->count==QCOM_DWC3_MAX_PORTS&&
		qcom_dwc3_power_events_get(QCOM_DWC3_LAYOUT_VENDOR)&&
		qcom_dwc3_power_events_get(QCOM_DWC3_LAYOUT_FLAT)&&
		!qcom_dwc3_power_events_get(QCOM_DWC3_LAYOUT_NONE),
		"register the power-event offsets as per-variant initdata");
	if(!events)return;
	binding.layout=QCOM_DWC3_LAYOUT_LEGACY;
	binding.qscratch=(qcom_dwc3_window){
		.base=(uint8_t*)test->l2,.length=sizeof(test->l2),
	};
	binding.mmio=&ops;
	binding.mmio_context=test;
	for(unsigned i=0;i<QCOM_DWC3_MAX_PORTS;i++){
		bool in=i&1U,out=!(i&2U);
		test->l2[events->offsets[i]/4U]=
			(in?QCOM_DWC3_PWR_EVENT_L2_IN:0)|
			(out?QCOM_DWC3_PWR_EVENT_L2_OUT:0);
		check(test,!dwc3_qcom_port_l2_status(&binding,i,&in_l2,&out_l2)&&
			in_l2==in&&out_l2==out,
			"decode each non-linear port power-event status register");
	}
	check(test,dwc3_qcom_port_l2_status(&binding,QCOM_DWC3_MAX_PORTS,
		&in_l2,&out_l2)==EINVAL,
		"reject a port index outside the power-event register table");
}

static void test_wrapper_metadata(dwc3_qcom_multiport_test*test){
	qcom_dwc3_binding binding;
	device_mem parent_mem={.base=0x60000000,.length=QCOM_DWC3_QSCRATCH_SIZE};
	device_mem child_mem={.base=0x61000000,.length=0xd93c};
	device parent={0},child={0};
	int wrap=of_path_offset(test->tree,"/wrap");
	int usb=of_path_offset(test->tree,"/wrap/usb@0");
	if(wrap<0||usb<0){
		check(test,false,"find wrapper metadata fixture");
		return;
	}
	parent.of=(of_node){.fdt=&test->tree,.node=wrap};
	parent.res=&parent_mem;
	child.of=(of_node){.fdt=&test->tree,.node=usb};
	child.res=&child_mem;
	child.parent=&parent;
	check(test,!qcom_dwc3_binding_parse(&child,&binding)&&
		binding.layout==QCOM_DWC3_LAYOUT_LEGACY&&
		binding.metadata_node==wrap&&binding.port_count==2&&
		binding.controller_irq==irq_find_mapping(test->domain,30)&&
		binding.ports[0].usb2_phy==0&&binding.ports[0].usb3_phy==1&&
		binding.ports[1].usb2_phy==2&&binding.ports[1].usb3_phy==3&&
		binding.ports[0].dp_hs_irq==(int)irq_find_mapping(test->domain,20)&&
		binding.ports[1].ss_irq==(int)irq_find_mapping(test->domain,25),
		"assign wrapper port metadata to one child controller IRQ");
}

static int dwc3_qcom_multiport_selftest(void){
	static bool ran;
	static int result;
	dwc3_qcom_multiport_test*test;
	int cleanup;
	if(ran)return result;
	ran=true;
	if(!(test=zalloc(sizeof(*test)))){
		result=ENOMEM;
		return result;
	}
	if((result=test_fixture(test))!=0)goto out;
	test_port_metadata(test);
	test_port_registers(test);
	test_wrapper_metadata(test);
	log_info("=== Qualcomm DWC3 multiport self test: %u passed, %u failed ===",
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

REGISTER_DRIVER_SELFTEST(qcom_dwc3_multiport,"dwc3-qcom-multiport",
	"Qualcomm DWC3 multiport PHY, IRQ and power-event self test",
	dwc3_qcom_multiport_selftest,SELFTEST_DEFAULT);
