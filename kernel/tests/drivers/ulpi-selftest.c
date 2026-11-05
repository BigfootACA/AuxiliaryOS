/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* ULPI transport and ChipIdea viewport self test. */

#define TAG "ulpi-selftest"
#include<defines.h>
#include<platform.h>
#include<assert.h>
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>
#include<errno.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/soc/reset.h>
#include<kernel/tests/selftest.h>
#include<kernel/usb/ulpi.h>
#include"../../drivers/usb/chipidea/ci.h"
#include"../../drivers/usb/chipidea/udc.h"
#include"../../drivers/usb/chipidea/host.h"

typedef struct ulpi_mock{
	uint8_t registers[256];
	unsigned reads,writes;
	int read_error,write_error;
}ulpi_mock;

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static int ulpi_mock_read(void*context,uint8_t address){
	ulpi_mock*mock=context;
	mock->reads++;
	if(mock->read_error)return mock->read_error;
	return mock->registers[address];
}

static int ulpi_mock_write(void*context,uint8_t address,uint8_t value){
	ulpi_mock*mock=context;
	mock->writes++;
	if(mock->write_error)return mock->write_error;
	mock->registers[address]=value;
	return 0;
}

static const ulpi_ops ulpi_mock_ops={
	.read=ulpi_mock_read,
	.write=ulpi_mock_write,
};

static void test_interface(void){
	device controller={.status=DEVICE_STARTED};
	ulpi_mock mock={0};
	ulpi*interface,*again;
	interface=ulpi_register_interface(&controller,&ulpi_mock_ops,&mock);
	check(interface!=NULL,"register a referenced ULPI interface");
	check(ulpi_register_interface(&controller,&ulpi_mock_ops,&mock)==NULL&&
		errno==EEXIST,"reject duplicate controller registration");
	again=ulpi_get_by_controller(&controller);
	check(again==interface&&ulpi_refcount(interface)==1,
		"reference the interface by controller");
	mock.registers[0x16]=0xaa;
	check(ulpi_read(again,0x16)==0xaa&&mock.reads==1,
		"read through the registered transport");
	check(ulpi_write(again,0x16,0x55)==0&&mock.writes==1&&
		mock.registers[0x16]==0x55,"write through the registered transport");
	check(ulpi_unregister_interface(interface)==EBUSY&&
		ulpi_refcount(interface)==1,
		"retain a referenced interface on removal");
	ulpi_put(again);
	check(ulpi_refcount(interface)==0,"drop the final interface reference");
	check(ulpi_unregister_interface(interface)==0,
		"remove an unreferenced interface");
	check(ulpi_register_interface(&controller,NULL,NULL)==NULL&&errno==EINVAL,
		"reject an interface without access operations");
}

static int ulpi_test_tree(fdt tree,uint8_t*blob,size_t size){
	int root,usb,ulpi,child;
	tree=blob;
	if(fdt_create_empty_tree(blob,size))return EIO;
	if((root=fdt_path_offset(tree,"/"))<0)return EIO;
	if((usb=fdt_add_subnode(tree,root,"usb@1000"))<0)return EIO;
	if((ulpi=fdt_add_subnode(tree,usb,"ulpi"))<0)return EIO;
	if((child=fdt_add_subnode(tree,ulpi,"disabled"))<0)return EIO;
	if(fdt_setprop_string(tree,child,"status","disabled"))return EIO;
	if((child=fdt_add_subnode(tree,ulpi,"phy"))<0)return EIO;
	if(fdt_setprop_string(tree,child,"status","okay"))return EIO;
	return child;
}

static void test_of_match(void){
	uint8_t blob[1024];
	fdt tree=blob;
	device controller={.status=DEVICE_STARTED};
	device consumer={.status=DEVICE_STARTED};
	ulpi_mock mock={0};
	ulpi*interface;
	int phy,usb;
	phy=ulpi_test_tree(tree,blob,sizeof(blob));
	check(phy>=0,"build an ULPI child tree");
	if(phy<0)return;
	usb=fdt_parent_offset(tree,phy);
	usb=fdt_parent_offset(tree,usb);
	controller.of=(of_node){.fdt=&tree,.node=usb};
	consumer.of=(of_node){.fdt=&tree,.node=phy};
	interface=ulpi_register_interface(&controller,&ulpi_mock_ops,&mock);
	check(interface!=NULL,"register an interface with an OF child");
	check(ulpi_of_fdt(interface)==tree&&ulpi_of_node(interface)==phy,
		"match the first available ID-less ULPI child");
	check(ulpi_get(&consumer)==interface&&ulpi_refcount(interface)==1,
		"match the consumer by its ULPI child node");
	ulpi_put(interface);
	check(ulpi_unregister_interface(interface)==0,
		"release the OF matched interface");
}

typedef struct ci_io_mock{
	uint8_t*memory;
	size_t length;
	uint8_t ulpi[256];
	uint32_t viewport;
	bool stuck_wakeup,stuck_run;
	bool require_power,powered;
	bool host,reject_host;
	unsigned unpowered_accesses;
	unsigned viewport_writes;
	unsigned sequence,reset_at,init_at,power_at,ulpi_at,ahb_at,host_at,mode_at,run_at;
}ci_io_mock;

static uint32_t ci_io_read(void*context,volatile void*address){
	ci_io_mock*mock=context;
	size_t offset=(const uint8_t*)address-mock->memory;
	if(offset+4U>mock->length)return 0xffffffffU;
	if(offset==0x170U)return mock->viewport;
	return *(volatile uint32_t*)(mock->memory+offset);
}

static void ci_io_write(void*context,volatile void*address,uint32_t value){
	ci_io_mock*mock=context;
	size_t offset=(const uint8_t*)address-mock->memory;
	if(offset+4U>mock->length)return;
	if(offset==0x140U+CI_OP_PORTSC||offset==0x140U+CI_OP_DEVLC){
		if(mock->require_power&&!mock->powered){
			mock->unpowered_accesses++;
			return;
		}
		mock->ulpi_at=++mock->sequence;
	}
	if(offset==0x170U){
		uint8_t reg=(uint8_t)(value>>16);
		mock->viewport_writes++;
		if(mock->require_power&&!mock->powered){
			mock->unpowered_accesses++;
			mock->viewport=CI_ULPI_WAKEUP|CI_ULPI_RUN;
			return;
		}
		if(value&CI_ULPI_WAKEUP)
			mock->viewport=mock->stuck_wakeup?CI_ULPI_WAKEUP:0;
		if(value&CI_ULPI_RUN){
			if(mock->stuck_run)mock->viewport=CI_ULPI_RUN;
			else if(value&CI_ULPI_WRITE){
				mock->ulpi[reg]=(uint8_t)value;
				mock->viewport=0;
			}else mock->viewport=(uint32_t)mock->ulpi[reg]<<8;
		}
		return;
	}
	if(offset==0x140U&&(value&CI_USBCMD_RST)){
		mock->reset_at=++mock->sequence;
		value&=~CI_USBCMD_RST;
		mock->ulpi[0x04]=0x55;
		mock->ulpi[0x96]=0;
		*(uint32_t*)(mock->memory+0x140U+CI_OP_PORTSC)=0;
		*(uint32_t*)(mock->memory+0xa0U)=0;
		*(uint32_t*)(mock->memory+0x1a8U)=0;
	}
	if(mock->host&&offset==0x144U){
		*(uint32_t*)(mock->memory+offset)&=~(value&0x3fU);
		return;
	}
	if(mock->host&&offset==0x140U){
		if(value&EHCI_CMD_RUN){
			mock->run_at=++mock->sequence;
			*(uint32_t*)(mock->memory+0x144U)&=~EHCI_STS_HALTED;
		}else *(uint32_t*)(mock->memory+0x144U)|=EHCI_STS_HALTED;
	}
	if(offset==0xa0U)mock->ahb_at=++mock->sequence;
	if(offset==0x1a8U&&(value&CI_USBMODE_CM)==CI_USBMODE_CM_HC){
		mock->host_at=++mock->sequence;
		if(mock->reject_host)return;
	}
	if(offset==0x1a8U&&(value&CI_USBMODE_CM)!=CI_USBMODE_CM_IDLE&&
	   (*(uint32_t*)(mock->memory+0xa0U)&BIT(7))&&
	   (*(uint32_t*)(mock->memory+0x140U)&BIT(25)))
		mock->ulpi[0x04]&=~0x18U;
	*(volatile uint32_t*)(mock->memory+offset)=value;
}

static void ci_io_init(ci_io_mock*mock,uint8_t*memory,size_t length){
	memzero(mock,sizeof(*mock));
	mock->memory=memory;
	mock->length=length;
}

static void test_ci_transport(void){
	uint32_t core[0x100]={0};
	ci_io_mock mock;
	ci_hdrc ci={0};
	int r;
	ci_io_init(&mock,(uint8_t*)core,sizeof(core));
	core[CI_CAP_OFFSET/4]=0x40;
	ci.base=(volatile uint8_t*)core;
	ci.base_length=sizeof(core);
	ci.read32=ci_io_read;
	ci.write32=ci_io_write;
	ci.io_context=&mock;
	check(ci_hdrc_map(&ci)==0&&ci.op==(volatile uint8_t*)core+0x140&&
		!ci.lpm,"map the operational registers from CAPLENGTH");
	mock.ulpi[4]=0x5a;
	check(ci_ulpi_read(&ci,4)==0x5a,
		"complete an ULPI read through WAKEUP and RUN");
	check(ci_ulpi_write(&ci,4,0xa5)==0&&mock.ulpi[4]==0xa5,
		"complete an ULPI write through WAKEUP and RUN");
	check(ci_hw_phymode_ulpi(&ci)==0&&
		(core[(0x140+CI_OP_PORTSC)/4]&CI_PORTSC_PTS_MASK)==
		CI_PORTSC_PTS_ULPI,"select the ULPI port mode");
	mock.stuck_wakeup=true;
	check(ci_ulpi_read(&ci,4)==ETIMEDOUT,
		"time out waiting for WAKEUP to clear");
	mock.stuck_wakeup=false;
	mock.stuck_run=true;
	check(ci_ulpi_write(&ci,4,0x11)==ETIMEDOUT,
		"time out waiting for RUN to clear");
	check(ci_ulpi_read(NULL,4)==EINVAL&&ci_ulpi_write(NULL,4,0)==EINVAL,
		"reject access without a mapped controller");
	core[CI_CAP_OFFSET/4]=0x40;
	core[(CI_CAP_OFFSET+CI_CAP_HCCPARAMS)/4]=CI_HCCPARAMS_LEN;
	mock.stuck_run=false;
	check(ci_hdrc_map(&ci)==0&&ci.lpm,"detect an LPM register layout");
	core[(0x140+CI_OP_DEVLC)/4]=0xffffffffU;
	check(ci_hw_phymode_ulpi(&ci)==0&&
		(core[(0x140+CI_OP_DEVLC)/4]&CI_DEVLC_PTS_MASK)==
		CI_DEVLC_PTS_ULPI,"select ULPI mode in the LPM layout");
	(void)r;
}

static void test_resources(void){
	uint32_t core[0x80],vendor[0x80];
	device_mem resources[2]={0};
	device dev={.status=DEVICE_STARTED,.res=resources};
	ci_hdrc ci={0};
	resources[0]=(device_mem){
		.next=&resources[1],.base=(uintptr_t)core,.length=sizeof(core),
	};
	resources[1]=(device_mem){.base=(uintptr_t)vendor,.length=sizeof(vendor)};
	check(ci_hdrc_msm_parse_resources(&dev,&ci)==0&&
		ci.base==(volatile uint8_t*)core&&ci.vendor==(volatile uint8_t*)vendor,
		"accept both controller register ranges");
	resources[0].length=CI_CAP_OFFSET+4U;
	check(ci_hdrc_msm_parse_resources(&dev,&ci)==ERANGE,
		"reject a controller range shorter than CAPLENGTH");
	resources[0].length=sizeof(core);
	resources[1].length=CI_MSM_HS_PHY_MIN_LENGTH-1U;
	check(ci_hdrc_msm_parse_resources(&dev,&ci)==ERANGE,
		"reject a vendor range shorter than the PHY POR registers");
	resources[1].length=sizeof(vendor);
	resources[0].next=NULL;
	check(ci_hdrc_msm_parse_resources(&dev,&ci)==EINVAL,
		"reject a controller without both register ranges");
}

static void test_por_and_ahb(void){
	uint32_t memory[0x100]={0};
	uint32_t*vendor=memory+0x200/sizeof(*memory);
	ci_io_mock mock;
	ci_hdrc ci={0};
	reset_controller controller={.private=&ci,.count=2};
	ci_io_init(&mock,(uint8_t*)memory,sizeof(memory));
	vendor[CI_MSM_HS_PHY_CTRL/4]=0x100;
	vendor[CI_MSM_HS_PHY_SEC_CTRL/4]=0x200;
	ci.vendor=(volatile uint8_t*)vendor;
	ci.vendor_length=0x200;
	ci.base=(volatile uint8_t*)memory;
	ci.base_length=0x200;
	ci.read32=ci_io_read;
	ci.write32=ci_io_write;
	ci.io_context=&mock;
	check(ci_hdrc_msm_por_reset(&controller,0)==0&&
		(vendor[CI_MSM_HS_PHY_CTRL/4]&CI_MSM_HS_PHY_POR_ASSERT)==0&&
		(vendor[CI_MSM_HS_PHY_CTRL/4]&0x100),
		"pulse and release POR reset ID 0");
	check(ci_hdrc_msm_por_reset(&controller,1)==0&&
		(vendor[CI_MSM_HS_PHY_SEC_CTRL/4]&CI_MSM_HS_PHY_POR_ASSERT)==0&&
		(vendor[CI_MSM_HS_PHY_SEC_CTRL/4]&0x200),
		"pulse and release POR reset ID 1");
	check(ci_hdrc_msm_por_reset(&controller,2)==EINVAL,
		"reject an unsupported POR reset ID");
	memory[0x98/4]=0;
	memory[0x9c/4]=CI_MSM_HS_PHY_TXFIFO_IDLE_FORCE_DIS;
	memory[0xa0/4]=CI_MSM_HS_PHY_ULPI_TX_PKT_EN_CLR_FIX;
	vendor[0x98/4]=0x12345678;
	vendor[0x9c/4]=0x23456789;
	vendor[0xa0/4]=0x34567890;
	check(ci_hdrc_msm_ahb_config(&ci)==0&&
		memory[0x98/4]==0x8&&
		!(memory[0x9c/4]&
			CI_MSM_HS_PHY_TXFIFO_IDLE_FORCE_DIS)&&
		!(memory[0xa0/4]&
			CI_MSM_HS_PHY_ULPI_TX_PKT_EN_CLR_FIX),
		"set posted AHB writes and clear both PHY workarounds");
	check(vendor[0x98/4]==0x12345678&&vendor[0x9c/4]==0x23456789&&
		vendor[0xa0/4]==0x34567890,
		"leave the corresponding offsets in the POR range untouched");
	ci.base_length=0xa0;
	check(ci_hdrc_msm_ahb_config(&ci)==ERANGE,
		"bound AHB access by the controller range");
}

typedef struct ci_phy_mock{
	ci_hdrc*ci;
	unsigned modes,powers,inits,exits,power_ons,power_offs;
	int init_error,power_error,mode_error;
	uint32_t mode_register;
}ci_phy_mock;

static int ci_phy_init(phy*lane){
	ci_phy_mock*state=lane->private;
	ci_io_mock*mock=state->ci->io_context;
	if(state->init_error)return state->init_error;
	mock->init_at=++mock->sequence;
	state->inits++;
	return 0;
}

static void ci_phy_exit(phy*lane){
	ci_phy_mock*state=lane->private;
	state->exits++;
}

static int ci_phy_mode(phy*lane,phy_mode mode,unsigned submode){
	ci_phy_mock*state=lane->private;
	ci_io_mock*mock=state->ci->io_context;
	(void)submode;
	state->modes++;
	mock->mode_at=++mock->sequence;
	if(state->mode_error)return state->mode_error;
	state->mode_register=ci_io_read(state->ci->io_context,state->ci->op+CI_OP_USBMODE);
	return ci_ulpi_write(state->ci,0x96,mode==PHY_MODE_USB_DEVICE?3:0);
}

static int ci_phy_power_on(phy*lane){
	ci_phy_mock*state=lane->private;
	ci_io_mock*mock=state->ci->io_context;
	if(state->power_error)return state->power_error;
	state->powers++;
	state->power_ons++;
	mock->power_at=++mock->sequence;
	mock->powered=true;
	return 0;
}

static void ci_phy_power_off(phy*lane){
	ci_phy_mock*state=lane->private;
	ci_io_mock*mock=state->ci->io_context;
	state->powers--;
	state->power_offs++;
	mock->powered=false;
}

static const phy_ops ci_phy_ops={
	.init=ci_phy_init,.exit=ci_phy_exit,
	.set_mode=ci_phy_mode,.power_on=ci_phy_power_on,.power_off=ci_phy_power_off,
};

static void test_reset_config(void){
	static uint32_t memory[0x100];
	static ci_gadget gadget;
	static device dev;
	static phy lane;
	static phy_provider provider;
	uint8_t blob[2048];
	fdt tree=blob;
	ci_io_mock mock;
	irq_chip chip={.name="ci-ehci-test"};
	irq_domain*domain;
	fdt32_t irq_cells[]={cpu_to_fdt32(2),cpu_to_fdt32(3)};
	ci_hdrc ci={.dev=&dev,.base=(uint8_t*)memory,.base_length=0x200,
		.vendor=(uint8_t*)memory+0x200,.vendor_length=0x200,
		.read32=ci_io_read,.write32=ci_io_write,.io_context=&mock};
	ci_phy_mock state={.ci=&ci};
	phy*lanes[]={&lane};
	int node,phy_node,intc;
	memzero(memory,sizeof(memory));
	dev=(device){.status=DEVICE_STARTED,.dma_mask=UINT32_MAX,
		.coherent_dma_mask=UINT32_MAX};
	node=ulpi_test_tree(tree,blob,sizeof(blob));
	check(node>=0,"create the controller reset topology");
	node=fdt_path_offset(tree,"/usb@1000");
	if(node<0)return;
	check(!fdt_setprop_u32(tree,node,"extcon",1),"describe external VBUS detection");
	phy_node=fdt_path_offset(tree,"/usb@1000/ulpi/phy");
	check(phy_node>=0&&!fdt_setprop_u32(tree,phy_node,"phandle",1)&&
		!fdt_setprop_u32(tree,phy_node,"#phy-cells",0),"describe the generic PHY provider");
	node=fdt_path_offset(tree,"/usb@1000");
	check(!fdt_setprop_u32(tree,node,"phys",1)&&
		!fdt_setprop_string(tree,node,"phy-names","usb-phy"),"connect the controller to its PHY");
	dev.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/usb@1000")};
	ci_io_init(&mock,(uint8_t*)memory,sizeof(memory));
	memory[CI_CAP_OFFSET/4]=0x40;
	check(!ci_hdrc_map(&ci)&&!ci_host_probe(&dev,&ci),"map the controller and PHY lifecycle");
	mock.require_power=true;
	check(ci_ulpi_read(&ci,4)==ETIMEDOUT&&mock.unpowered_accesses==1,
		"the viewport rejects ULPI access while the PHY is unpowered");
	mock.unpowered_accesses=0;
	lane=(phy){.dev=&dev,.ops=&ci_phy_ops,.private=&state,
		.of_node=fdt_path_offset(tree,"/usb@1000/ulpi/phy"),.of_node_valid=true};
	provider=(phy_provider){.dev=&dev,.phys=lanes,.count=1,.cells=0};
	check(!phy_provider_register(&provider)&&!ci_host_phy_prepare(&ci)&&
		!state.inits&&!state.powers,"resolve the provider without powering the PHY");
	ci.reset_done=ci_hdrc_msm_reset_config;
	state.init_error=EIO;
	check(ci_core_device_mode(&ci)==EIO&&!state.powers&&!lane.init_count,
		"propagate reset-time PHY initialization failure");
	state.init_error=0,state.power_error=EIO;
	check(ci_core_device_mode(&ci)==EIO&&!state.powers&&!lane.init_count&&
		state.inits==state.exits,"balance initialization on reset-time power failure");
	state.power_error=0;
	check(!ci_core_device_mode(&ci)&&state.modes==1&&state.powers==1&&
		(state.mode_register&CI_USBMODE_CM)==CI_USBMODE_CM_DC&&mock.ulpi[0x96]==3&&
		mock.reset_at<mock.init_at&&mock.init_at<mock.power_at&&
		mock.power_at<mock.ulpi_at&&!mock.unpowered_accesses,
		"reset initializes and powers a cold PHY before selecting device mode");
	check((memory[0x140/4]&CI_USBCMD_HSPHY_SESS_VLD_CTRL)&&
		(memory[(0x140+CI_OP_PORTSC)/4]&CI_PORTSC_PTS_MASK)==CI_PORTSC_PTS_ULPI&&
		(memory[0xa0/4]&CI_MSM_HS_PHY_SESS_VLD_CTRL_EN)&&!(mock.ulpi[0x04]&0x18),
		"restore PHY mode and both session-valid controls with normal signalling");
	check(!ci_core_host_mode(&ci)&&state.modes==2&&state.powers==1&&
		(state.mode_register&CI_USBMODE_CM)==CI_USBMODE_CM_HC&&mock.ulpi[0x96]==0,
		"reconfigure the PHY after selecting host mode too");
	memzero(&gadget,sizeof(gadget));
	gadget.ci=&ci;
	gadget.gadget.controller_data=&gadget;
	check(!ci_gadget_ops.udc_stop(&gadget.gadget)&&!state.powers&&
		!lane.init_count&&!lane.power_count&&state.inits==state.exits&&
		state.power_ons==state.power_offs,"controller stop releases both PHY votes");
	gadget.registered=true;
	state.mode_error=EIO;
	check(ci_gadget_ops.udc_start(&gadget.gadget,NULL)==EIO&&!state.powers&&
		!lane.init_count&&!lane.power_count&&state.inits==state.exits,
		"failed device-mode restoration cleans up reset-time PHY votes");
	state.mode_error=0;
	check(!ci_core_device_mode(&ci)&&state.power_ons==3&&lane.init_count==1&&
		lane.power_count==1,"reset after controller stop reacquires exactly one PHY vote");
	ci_host_phy_stop(&ci);
	intc=fdt_add_subnode(tree,0,"intc");
	check(intc>=0&&!fdt_setprop_u32(tree,intc,"#interrupt-cells",1)&&
		!fdt_setprop_u32(tree,intc,"phandle",2),"describe the mock EHCI interrupt domain");
	node=fdt_path_offset(tree,"/usb@1000");
	check(!fdt_setprop(tree,node,"interrupts-extended",irq_cells,sizeof(irq_cells)),
		"connect the real EHCI path to the mock interrupt");
	dev.of.node=node;
	lane.of_node=fdt_path_offset(tree,"/usb@1000/ulpi/phy");
	intc=fdt_path_offset(tree,"/intc");
	domain=irq_domain_create("ci-ehci-test",tree,intc,8,&chip,NULL,NULL,NULL,0);
	check(domain!=NULL,"create the mock EHCI interrupt domain");
	if(domain){
		memory[CI_CAP_OFFSET/4]=0x01000040;
		memory[(CI_CAP_OFFSET+4U)/4]=1;
		memory[0x144/4]=EHCI_STS_HALTED;
		mock.host=true;
		ci.op_length=CI_OP_MIN_LENGTH;
		check(ci_host_start(&ci)==ERANGE&&!lane.init_count&&!lane.power_count&&
			state.inits==state.exits&&state.power_ons==state.power_offs&&!mock.run_at,
			"EHCI platform reset failure releases the newly acquired PHY votes");
		ci.op_length=ci.base_length-0x140U;
		mock.reject_host=true;
		check(ci_host_start(&ci)==ENODEV&&!lane.init_count&&!lane.power_count&&
			state.inits==state.exits&&state.power_ons==state.power_offs&&!mock.run_at,
			"EHCI host-mode configuration failure releases both PHY votes");
		mock.reject_host=false;
		state.mode_error=EIO;
		check(ci_host_start(&ci)==EIO&&!lane.init_count&&!lane.power_count&&
			state.inits==state.exits&&state.power_ons==state.power_offs&&!mock.run_at,
			"EHCI PHY host-mode failure balances initialization and power");
		state.mode_error=0;
		for(unsigned cycle=0;cycle<2;cycle++){
			int started=ci_host_start(&ci);
			check(!started&&lane.init_count==1&&lane.power_count==1&&
				mock.reset_at<mock.init_at&&mock.init_at<mock.power_at&&
				mock.power_at<mock.ulpi_at&&mock.ulpi_at<mock.ahb_at&&
				mock.ahb_at<mock.host_at&&mock.host_at<mock.mode_at&&
				mock.mode_at<mock.run_at&&
				(state.mode_register&CI_USBMODE_CM)==CI_USBMODE_CM_HC&&
				!mock.ulpi[0x96]&&!(mock.ulpi[0x04]&0x18)&&!mock.unpowered_accesses,
				"real EHCI reset restores the powered PHY and host mode before RUN");
			if(started)break;
			usb_hcd*hcd=&ci.host->ehci.hcd;
			int locked=usb_hcd_scan_lock(hcd);
			check(!locked,"serialize EHCI restart against the root-port poller");
			if(!locked){
				hcd->ops->stop(hcd);
				ci.op_length=CI_OP_MIN_LENGTH;
				check(hcd->ops->start(hcd)==ERANGE&&!lane.init_count&&!lane.power_count&&
					state.inits==state.exits&&state.power_ons==state.power_offs,
					"EHCI restart callback failure unwinds votes without host-start cleanup");
				ci.op_length=ci.base_length-0x140U;
				mock.reject_host=true;
				check(hcd->ops->start(hcd)==ENODEV&&!lane.init_count&&!lane.power_count&&
					state.inits==state.exits&&state.power_ons==state.power_offs,
					"EHCI restart host-mode error unwinds newly acquired votes");
				mock.reject_host=false;
				check(!hcd->ops->start(hcd)&&lane.init_count==1&&lane.power_count==1&&
					mock.reset_at<mock.init_at&&mock.init_at<mock.power_at&&
					mock.power_at<mock.ulpi_at&&mock.ulpi_at<mock.ahb_at&&
					mock.ahb_at<mock.host_at&&mock.host_at<mock.mode_at&&
					mock.mode_at<mock.run_at,"EHCI restart retries the complete reset sequence");
				usb_hcd_scan_unlock(hcd);
			}
			check(!ci_host_stop(&ci)&&!lane.init_count&&!lane.power_count&&
				state.inits==state.exits&&state.power_ons==state.power_offs,
				"EHCI stop balances cold and repeated reset PHY votes");
		}
		check(!irq_domain_dispose_mappings(domain)&&!irq_domain_remove(domain),
			"release the mock EHCI interrupt domain");
	}
	check(!ci_host_remove(&dev,&ci)&&!state.powers&&!lane.init_count&&
		!lane.power_count&&state.inits==state.exits&&state.power_ons==state.power_offs&&
		!mock.unpowered_accesses&&!phy_provider_unregister(&provider),
		"remove balances repeated reset/stop cycles without unpowered ULPI accesses");
}

static void test_child_failure(void){
	device controller={.status=DEVICE_STARTED};
	ulpi_mock mock={0};
	ulpi*interface=ulpi_register_interface(&controller,&ulpi_mock_ops,&mock);
	ulpi*child=ulpi_get_by_controller(&controller);
	check(interface&&child,"acquire the transport for a prospective child");
	ulpi_put(child);
	check(ulpi_unregister_interface(interface)==0,
		"release bootstrap state after a child probe failure");
}

static int ulpi_selftest(void){
	passed=failed=0;
	test_interface();
	test_of_match();
	test_ci_transport();
	test_resources();
	test_por_and_ahb();
	test_reset_config();
	test_child_failure();
	log_info("ULPI self test done: %u passed, %u failed",passed,failed);
	errno=0;
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ulpi,"ulpi","ULPI transport and ChipIdea viewport",
	ulpi_selftest,SELFTEST_DEFAULT);
