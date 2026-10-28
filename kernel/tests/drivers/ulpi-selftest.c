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
#include<kernel/soc/reset.h>
#include<kernel/tests/selftest.h>
#include<kernel/usb/ulpi.h>
#include"../../drivers/usb/chipidea/ci.h"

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
	unsigned viewport_writes;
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
	if(offset==0x170U){
		uint8_t reg=(uint8_t)(value>>16);
		mock->viewport_writes++;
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
		"reject a vendor range shorter than the AHB registers");
	resources[1].length=sizeof(vendor);
	resources[0].next=NULL;
	check(ci_hdrc_msm_parse_resources(&dev,&ci)==EINVAL,
		"reject a controller without both register ranges");
}

static void test_por_and_ahb(void){
	uint32_t vendor[0x80]={0};
	ci_io_mock mock;
	ci_hdrc ci={0};
	reset_controller controller={.private=&ci,.count=2};
	ci_io_init(&mock,(uint8_t*)vendor,sizeof(vendor));
	vendor[CI_MSM_HS_PHY_CTRL/4]=0x100;
	vendor[CI_MSM_HS_PHY_SEC_CTRL/4]=0x200;
	ci.vendor=(volatile uint8_t*)vendor;
	ci.vendor_length=sizeof(vendor);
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
	vendor[CI_MSM_HS_PHY_AHB_MODE/4]=0;
	vendor[CI_MSM_HS_PHY_GENCONFIG/4]=CI_MSM_HS_PHY_TXFIFO_IDLE_FORCE_DIS;
	vendor[CI_MSM_HS_PHY_GENCONFIG_2/4]=CI_MSM_HS_PHY_ULPI_TX_PKT_EN_CLR_FIX;
	check(ci_hdrc_msm_ahb_config(&ci)==0&&
		vendor[CI_MSM_HS_PHY_AHB_MODE/4]==0x8&&
		!(vendor[CI_MSM_HS_PHY_GENCONFIG/4]&
			CI_MSM_HS_PHY_TXFIFO_IDLE_FORCE_DIS)&&
		!(vendor[CI_MSM_HS_PHY_GENCONFIG_2/4]&
			CI_MSM_HS_PHY_ULPI_TX_PKT_EN_CLR_FIX),
		"set posted AHB writes and clear both PHY workarounds");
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
	test_child_failure();
	log_info("ULPI self test done: %u passed, %u failed",passed,failed);
	errno=0;
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ulpi,"ulpi","ULPI transport and ChipIdea viewport",
	ulpi_selftest,SELFTEST_DEFAULT);
