/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * PCI glue for every class-compliant xHCI host controller
 */

#define TAG "xhci-pci"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include <kernel/core/boot-trace.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/firmware/firmware.h>
#include<kernel/pci/pci.h>
#include<kernel/usb/usb.h>
#include<platform.h>
#include"xhci.h"

#define PCI_CLASS_SERIAL_USB_XHCI 0x0c0330
#define PCI_VENDOR_ID_INTEL       0x8086
#define PCI_VENDOR_ID_ASMEDIA     0x1b21
#define PCI_VENDOR_ID_RENESAS     0x1912
#define PCI_VENDOR_ID_SONY        0x104d

#define INTEL_XUSB2PR             0xd0
#define INTEL_USB2PRM             0xd4
#define INTEL_USB3_PSSEN          0xd8
#define INTEL_USB3PRM             0xdc

#define ASMEDIA_DATA_WRITE0       0xf8
#define ASMEDIA_DATA_WRITE1       0xfc
#define ASMEDIA_CONTROL           0xe0
#define ASMEDIA_CONTROL_WRITE     BIT(1)
#define ASMEDIA_WRITE_REG_COMMAND 0x10423U
#define ASMEDIA_FLOW_CONTROL_ADDR 0xfa30U
#define ASMEDIA_FLOW_CONTROL_DATA 0xbaU

#define RENESAS_FW_NAME                    "renesas_usb_fw.mem"
#define RENESAS_FW_STATUS                  0xf4
#define RENESAS_FW_STATUS_MSB              0xf5
#define RENESAS_ROM_STATUS                 0xf6
#define RENESAS_DATA0                      0xf8
#define RENESAS_DATA1                      0xfc
#define RENESAS_FW_DOWNLOAD_ENABLE         BIT(0)
#define RENESAS_FW_DOWNLOAD_LOCK           BIT(1)
#define RENESAS_FW_RESULT_MASK             (7U<<4)
#define RENESAS_FW_RESULT_SUCCESS          BIT(4)
#define RENESAS_FW_RESULT_ERROR            BIT(5)
#define RENESAS_ROM_EXISTS                 BIT(15)
#define RENESAS_RETRY                      50000U

static int asmedia_wait_write(pci_dev*pdev){
	uint8_t value;
	int r;
	for(unsigned retry=0;retry<1000U;retry++){
		if((r=pci_read_config_byte(pdev,ASMEDIA_CONTROL,&value))!=0)return r;
		if(value==0xffU)RET(EIO);
		if(!(value&ASMEDIA_CONTROL_WRITE))return 0;
		usleep(50);
	}
	RET(ETIMEDOUT);
}

static int asmedia_modify_flow_control(pci_dev*pdev){
	CHKRET(asmedia_wait_write(pdev));
	CHKRET(pci_write_config_dword(pdev,ASMEDIA_DATA_WRITE0,ASMEDIA_WRITE_REG_COMMAND));
	CHKRET(pci_write_config_dword(pdev,ASMEDIA_DATA_WRITE1,ASMEDIA_FLOW_CONTROL_ADDR));
	CHKRET(pci_write_config_byte(pdev,ASMEDIA_CONTROL,ASMEDIA_CONTROL_WRITE));
	CHKRET(asmedia_wait_write(pdev));
	CHKRET(pci_write_config_dword(pdev,ASMEDIA_DATA_WRITE0,ASMEDIA_FLOW_CONTROL_DATA));
	CHKRET(pci_write_config_dword(pdev,ASMEDIA_DATA_WRITE1,0));
	return pci_write_config_byte(pdev,ASMEDIA_CONTROL,ASMEDIA_CONTROL_WRITE);
}

static void intel_route_ports(pci_dev*pdev){
	pci_dev*companion=NULL;
	uint32_t ports;
	int r;
	if(pdev->subsystem_vendor==PCI_VENDOR_ID_SONY&&pdev->subsystem_device==0x90a8)return;
	while((companion=pci_get_device(PCI_VENDOR_ID_INTEL,PCI_ANY_ID,companion)))
		if(companion!=pdev&&companion->class==0x0c0320)break;
	if(!companion)return;
	if((r=pci_read_config_dword(pdev,INTEL_USB3PRM,&ports))!=0)goto fail;
	if((r=pci_write_config_dword(pdev,INTEL_USB3_PSSEN,ports))!=0)goto fail;
	if((r=pci_read_config_dword(pdev,INTEL_USB2PRM,&ports))!=0)goto fail;
	if((r=pci_write_config_dword(pdev,INTEL_XUSB2PR,ports))!=0)goto fail;
	return;
fail:
	log_warn("%s: Intel xHCI port routing failed: %s",pdev->name,strerror(r));
}

static bool renesas_needs_firmware(const pci_dev*pdev){
	return pdev&&pdev->vendor==PCI_VENDOR_ID_RENESAS&&(pdev->device==0x0014||pdev->device==0x0015);
}

static int renesas_firmware_state(pci_dev*pdev){
	uint8_t state;
	CHKRET(pci_read_config_byte(pdev,RENESAS_FW_STATUS,&state));
	if(state&RENESAS_FW_DOWNLOAD_LOCK)
		return state&RENESAS_FW_RESULT_SUCCESS?0:EIO;
	if(state&RENESAS_FW_DOWNLOAD_ENABLE)RET(EIO);
	switch(state&RENESAS_FW_RESULT_MASK){
		case 0:return 1;
		case RENESAS_FW_RESULT_SUCCESS:return 0;
		case RENESAS_FW_RESULT_ERROR:return ENODEV;
		default:return EPROTO;
	}
}

static int renesas_firmware_verify(const firmware*fw){
	uint16_t version_pointer;
	if(unlikely(!fw||!fw->data||fw->size<0x1000U||fw->size>=0x10000U||(fw->size&3U)))RET(EINVAL);
	if(fw->data[0]!=0x55U||fw->data[1]!=0xaaU)RET(EPROTO);
	version_pointer=(uint16_t)fw->data[4]|((uint16_t)fw->data[5]<<8);
	if((size_t)version_pointer+2U>=fw->size)RET(EPROTO);
	return 0;
}

static uint32_t renesas_firmware_word(const firmware*fw,size_t index){
	const uint8_t*p=fw->data+index*4U;
	return (uint32_t)p[0]|((uint32_t)p[1]<<8)|
		((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}

static int renesas_wait_data(pci_dev*pdev,unsigned page){
	uint8_t status;
	int r;
	for(unsigned retry=0;retry<RENESAS_RETRY;retry++){
		if((r=pci_read_config_byte(pdev,RENESAS_FW_STATUS_MSB,&status))!=0)
			return r;
		if(!(status&BIT(page)))return 0;
		usleep(10);
	}
	RET(ETIMEDOUT);
}

static int renesas_download_firmware(pci_dev*pdev,const firmware*fw){
	uint8_t status;
	int r;
	CHKRET(pci_write_config_byte(pdev,RENESAS_FW_STATUS,RENESAS_FW_DOWNLOAD_ENABLE));
	for(size_t index=0;index<fw->size/4U;index++){
		unsigned page=index&1U;
		if((r=renesas_wait_data(pdev,page))!=0)goto abort;
		if((r=pci_write_config_dword(pdev,page?RENESAS_DATA1:RENESAS_DATA0,renesas_firmware_word(fw,index)))!=0)goto abort;
		usleep(100);
		if((r=pci_write_config_byte(pdev,RENESAS_FW_STATUS_MSB,(uint8_t)BIT(page)))!=0)goto abort;
	}
	for(unsigned retry=0;retry<RENESAS_RETRY;retry++){
		if((r=pci_read_config_byte(pdev,RENESAS_FW_STATUS_MSB,&status))!=0)
			goto abort;
		if(!(status&3U))break;
		if(retry+1U==RENESAS_RETRY){
			r=ETIMEDOUT;
			goto abort;
		}
		usleep(10);
	}
	if((r=pci_write_config_byte(pdev,RENESAS_FW_STATUS,0))!=0)return r;
	for(unsigned retry=0;retry<RENESAS_RETRY;retry++){
		r=renesas_firmware_state(pdev);
		if(r!=1)return r;
		usleep(10);
	}
	RET(ETIMEDOUT);
abort:
	(void)pci_write_config_byte(pdev,RENESAS_FW_STATUS,0);
	return r;
}

static int renesas_prepare(pci_dev*pdev){
	const firmware*fw=NULL;
	uint16_t rom=0;
	bool has_rom=false;
	int r;
	if(!renesas_needs_firmware(pdev))return 0;
	if(pci_read_config_word(pdev,RENESAS_ROM_STATUS,&rom)==0)
		has_rom=!!(rom&RENESAS_ROM_EXISTS);
	if(has_rom&&(rom&RENESAS_FW_RESULT_MASK)==RENESAS_FW_RESULT_SUCCESS)
		return 0;
	r=renesas_firmware_state(pdev);
	if(r!=1)return r;
	if((r=request_firmware(&fw,RENESAS_FW_NAME,pci_dma_device(pdev)))!=0){
		if(has_rom){
			log_warn("%s: %s unavailable, falling back to external ROM",pdev->name,RENESAS_FW_NAME);
			return 0;
		}
		return r;
	}
	r=renesas_firmware_verify(fw);
	if(!r)r=renesas_download_firmware(pdev,fw);
	release_firmware(fw);
	return r;
}

static bool xhci_pci_bar_valid(const pci_dev*pdev){
	const struct pci_resource*bar=pdev?&pdev->resource[0]:NULL;
	return bar&&bar->assigned&&(bar->flags&PCI_RESOURCE_MEM)&&bar->virt&&bar->size>=0x420U;
}

static void xhci_pci_trace_failure(pci_dev *pdev, const char *stage, int error)
{
	const struct pci_resource *bar = &pdev->resource[0];
	uintptr_t trace_base;
	size_t trace_size;
	int saved_errno = errno;

	log_warn("%s: xHCI probe failed at %s: %s",
		 pdev->name, stage, strerror(error));
	if (!boot_trace_get_range(&trace_base, &trace_size))
		return;
	log_debug("%s: xHCI trace pci-stage=%s error=%d BAR0 assigned=%u flags=%#x"
		 " bus=%#" FMT_H64 " cpu=%#" FMT_H64 " size=%#" FMT_H64
		 " virt=%p irq-mode=%u",
		 pdev->name, stage, error, bar->assigned, bar->flags,
		 bar->bus_addr, bar->cpu_addr, bar->size, bar->virt, pdev->irq_mode);
	errno = saved_errno;
}

bool xhci_pci_should_retain(const xhci_controller*xhci){
	return xhci&&(__atomic_load_n(&xhci->dma_retained,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&xhci->dead,__ATOMIC_ACQUIRE));
}

bool xhci_pci_remove_retains(xhci_controller*xhci){
	if(!xhci_pci_should_retain(xhci))return false;
	if(xhci->pdev)pci_clear_master(xhci->pdev);
	return true;
}

static int xhci_pci_probe(pci_dev*pdev,const struct pci_device_id*id){
	xhci_controller*xhci;
	device*dma_dev;
	void*base;
	size_t length;
	bool controller_init_started=false;
	int cleanup;
	int r;
	const char *stage = "pci-enable";
	(void)id;
	if(unlikely(!pdev))RET(EINVAL);
	xhci=pci_get_drvdata(pdev);
	if(xhci){
		if(xhci_pci_should_retain(xhci)){
			r=xhci_controller_destroy(xhci);
			if(r||xhci_pci_should_retain(xhci)){
				pci_clear_master(pdev);
				log_warn("%s: DMA retained, controller not quiesced",pdev->name);
				RET(r?:EIO);
			}
			pci_set_drvdata(pdev,NULL);
			free(xhci);
			xhci=NULL;
		}
		else RET(EBUSY);
	}
	if(unlikely(!(xhci=zalloc(sizeof(*xhci)))))RET(ENOMEM);
	r = pci_enable_device(pdev);
	if (r) {
		xhci_pci_trace_failure(pdev, stage, r);
		goto fail;
	}
	stage = "firmware-prepare";
	if((r=renesas_prepare(pdev))!=0)goto disable;
	if(pdev->vendor==PCI_VENDOR_ID_ASMEDIA&&pdev->device==0x1142&&(r=asmedia_modify_flow_control(pdev))!=0)
		log_warn("%s: ASMedia flow-control quirk failed: %s",pdev->name,strerror(r));
	if(pdev->vendor==PCI_VENDOR_ID_INTEL)intel_route_ports(pdev);
	pci_set_master(pdev);
	stage = "dma-device";
	dma_dev=pci_dma_device(pdev);
	if(!dma_dev){
		r=ENODEV;
		goto disable;
	}
	stage = "bar-map";
	if(!xhci_pci_bar_valid(pdev)){
		log_debug(
			"%s: BAR0 invalid assigned=%u flags=0x%x size=0x%llx cpu=0x%llx virt=%p",
			pdev->name,pdev->resource[0].assigned,pdev->resource[0].flags,
			(unsigned long long)pdev->resource[0].size,
			(unsigned long long)pdev->resource[0].cpu_addr,pdev->resource[0].virt
		);
		r=ENODEV;
		goto disable;
	}
	length=(size_t)pci_resource_len(pdev,0);
	base=pci_iomap(pdev,0);
	stage = "controller-init";
	controller_init_started=true;
	if((r=xhci_controller_init(xhci,dma_dev,pdev,base,length,"xhci-pci"))!=0)
		goto disable;
	xhci->pci_enabled=true;
	pci_set_drvdata(pdev,xhci);
	log_info("%s: xHCI %x.%02x, %u ports, %u slots",pdev->name,xhci->version>>8,xhci->version&0xff,xhci->max_ports,xhci->max_slots);
	return 0;
disable:
	xhci_pci_trace_failure(pdev, stage, r);
	if(!controller_init_started){
		pci_clear_master(pdev);
		pci_disable_device(pdev);
		goto fail;
	}
	xhci->pdev=pdev;
	xhci->pci_enabled=true;
	if((cleanup=xhci_controller_destroy(xhci))!=0){
		pci_set_drvdata(pdev,xhci);
		if(xhci_pci_should_retain(xhci)){
			pci_clear_master(pdev);
			log_warn("%s: DMA retained, controller not quiesced",pdev->name);
		}
		return cleanup;
	}
fail:
	free(xhci);
	return r;
}

static int xhci_pci_quiesce(pci_dev*pdev){
	xhci_controller*xhci=pci_get_drvdata(pdev);
	int r;
	if(!xhci)return 0;
	r=xhci_controller_destroy(xhci);
	if(xhci_pci_should_retain(xhci)){
		pci_clear_master(pdev);
		log_warn("%s: DMA retained, controller not quiesced",pdev->name);
	}
	return r;
}

static void xhci_pci_remove(pci_dev*pdev){
	xhci_controller*xhci=pci_get_drvdata(pdev);
	int r;
	if(!xhci)return;
	if(xhci_pci_remove_retains(xhci)){
		r=xhci_controller_destroy(xhci);
		if(!r&&!xhci_pci_should_retain(xhci)){
			pci_set_drvdata(pdev,NULL);
			free(xhci);
		}else log_warn("%s: DMA retained, controller not quiesced",pdev->name);
		return;
	}
	/* PCI core normally calls quiesce first.  Avoid touching controller MMIO
	* again after quiesce has disabled the function; retain the fallback for
	* callers which release a bound device without a separate quiesce pass. */
	if(xhci->hcd.bus.registered||xhci->running||xhci->pci_enabled){
		r=xhci_controller_destroy(xhci);
		if(r){
			if(xhci_pci_should_retain(xhci)){
				pci_clear_master(pdev);
				log_warn("%s: DMA retained, controller not quiesced",pdev->name);
			}else WARN_ON(r);
			return;
		}
	}
	pci_set_drvdata(pdev,NULL);
	free(xhci);
}

static const struct pci_device_id xhci_pci_ids[]={
	{
		.vendor=PCI_ANY_ID,
		.device=PCI_ANY_ID,
		.subvendor=PCI_ANY_ID,
		.subdevice=PCI_ANY_ID,
		.class=PCI_CLASS_SERIAL_USB_XHCI,
		.class_mask=0xffffff,
	},
	{},
};

static int xhci_pci_handoff_prepare(pci_dev*pdev,void**prepared){
	return xhci_handoff_prepare(pci_get_drvdata(pdev),prepared);
}

static int xhci_pci_handoff_drain(pci_dev*pdev,void*prepared){
	(void)pdev;
	return xhci_handoff_drain(prepared,1000);
}

static void xhci_pci_handoff_rollback(pci_dev*pdev,void*prepared){
	(void)pdev;
	xhci_handoff_rollback(prepared);
}

static void xhci_pci_handoff_release(pci_dev*pdev,void*prepared){
	(void)pdev;
	xhci_handoff_release(prepared);
}

static int xhci_pci_handoff_stop(pci_dev*pdev,void*prepared){
	(void)pdev;
	return xhci_handoff_stop(prepared,1000);
}

static const pci_handoff_ops xhci_pci_handoff_ops={
	.prepare=xhci_pci_handoff_prepare,
	.drain=xhci_pci_handoff_drain,
	.rollback=xhci_pci_handoff_rollback,
	.release=xhci_pci_handoff_release,
	.stop=xhci_pci_handoff_stop,
};

static pci_driver xhci_pci_driver={
	.name="xhci-pci",
	.id_table=xhci_pci_ids,
	.probe=xhci_pci_probe,
	.quiesce=xhci_pci_quiesce,
	.remove=xhci_pci_remove,
	.handoff=&xhci_pci_handoff_ops,
};

REGISTER_PCI_DRIVER(xhci_pci_driver);
