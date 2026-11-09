/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * TEWS TPCI-200 IndustryPack PCI carrier.
 */

#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include<kernel/ipack.h>

#define TPCI200_VENDOR_ID             0x1498U
#define TPCI200_DEVICE_ID             0x30C8U
#define TPCI200_SUBVENDOR_ID          0x1498U
#define TPCI200_SUBDEVICE_ID          0x300AU
#define TPCI200_SLOT_COUNT            4U

#define TPCI200_CFG_BAR               0U
#define TPCI200_INTERFACE_BAR         2U
#define TPCI200_IO_ID_INT_BAR         3U
#define TPCI200_MEM16_BAR             4U
#define TPCI200_MEM8_BAR              5U

#define TPCI200_IO_OFFSET             0x0000U
#define TPCI200_ID_OFFSET             0x0080U
#define TPCI200_INT_OFFSET            0x00C0U
#define TPCI200_SLOT_REG_INTERVAL     0x0100U
#define TPCI200_IO_SIZE               0x0080U
#define TPCI200_ID_SIZE               0x0040U
#define TPCI200_INT_SIZE              0x0040U
#define TPCI200_MEM8_INTERVAL         0x00400000U
#define TPCI200_MEM16_INTERVAL        0x00800000U
#define TPCI200_MEM8_SIZE             0x00400000U
#define TPCI200_MEM16_SIZE            0x00800000U

#define TPCI200_CONTROL_BASE          0x02U
#define TPCI200_RESET                  0x0AU
#define TPCI200_STATUS                 0x0CU
#define TPCI200_INT0_ENABLE            0x0040U
#define TPCI200_INT1_ENABLE            0x0080U
#define TPCI200_CLOCK_32MHZ            0x0001U
#define TPCI200_TIMEOUT_MASK           0xF000U
#define TPCI200_ERROR_MASK             0x0F00U
#define TPCI200_SLOT_IRQ_MASK          0x00FFU

typedef struct tpci200_slot tpci200_slot;
typedef struct tpci200 tpci200;

struct tpci200_slot{
	ipack_device*device;
	ipack_irq_handler handler;
	void*arg;
};

struct tpci200{
	pci_dev*pci;
	uint8_t*config;
	uint8_t*interface;
	uint8_t*io_id_int;
	uint8_t*mem8;
	uint8_t*mem16;
	ipack_bus*bus;
	tpci200_slot slots[TPCI200_SLOT_COUNT];
	spinlock lock;
	unsigned irq;
	bool irq_registered;
	bool vectors_allocated;
};

static uint16_t tpci200_read_reg(tpci200*board,unsigned offset){
	return mmio_read16(board->interface+offset);
}

static void tpci200_write_reg(tpci200*board,unsigned offset,uint16_t value){
	mmio_write16(board->interface+offset,value);
}

static void tpci200_slot_mask(tpci200*board,unsigned slot,uint16_t mask,bool set){
	uint16_t value;
	if(slot>=TPCI200_SLOT_COUNT)return;
	spinlock_lock(&board->lock);
	value=tpci200_read_reg(board,TPCI200_CONTROL_BASE+slot*2U);
	value=set?value|mask:value&~mask;
	tpci200_write_reg(board,TPCI200_CONTROL_BASE+slot*2U,value);
	spinlock_unlock(&board->lock);
}

static bool tpci200_irq(unsigned irq,void*arg){
	tpci200*board=arg;
	uint16_t status;
	bool handled=false;
	(void)irq;
	if(!board||!board->interface)return false;
	status=tpci200_read_reg(board,TPCI200_STATUS);
	if(!(status&TPCI200_SLOT_IRQ_MASK))return false;
	for(unsigned slot=0;slot<TPCI200_SLOT_COUNT;slot++){
		tpci200_slot*entry=&board->slots[slot];
		uint16_t bits=(uint16_t)(3U<<(slot*2U));
		ipack_irq_handler handler;
		void*handler_arg;
		if(!(status&bits))continue;
		handled=true;
		spinlock_lock(&board->lock);
		handler=entry->handler,handler_arg=entry->arg;
		spinlock_unlock(&board->lock);
		if(handler)handler(handler_arg);
		else tpci200_slot_mask(board,slot,TPCI200_INT0_ENABLE|TPCI200_INT1_ENABLE,false);
	}
	return handled;
}

static tpci200*tpci200_from_device(ipack_device*dev){
	if(!dev||!dev->bus)return NULL;
	return dev->bus->private_data;
}

static int tpci200_request_irq(
	ipack_device*dev,ipack_irq_handler handler,void*arg
){
	tpci200*board=tpci200_from_device(dev);
	tpci200_slot*slot;
	if(!board||!handler||dev->slot>=TPCI200_SLOT_COUNT)RET(EINVAL);
	slot=&board->slots[dev->slot];
	spinlock_lock(&board->lock);
	if(slot->handler){spinlock_unlock(&board->lock);RET(EBUSY);}
	slot->device=dev,slot->handler=handler,slot->arg=arg;
	spinlock_unlock(&board->lock);
	tpci200_slot_mask(board,dev->slot,
		TPCI200_INT0_ENABLE|TPCI200_INT1_ENABLE,true);
	return 0;
}

static int tpci200_free_irq(ipack_device*dev){
	tpci200*board=tpci200_from_device(dev);
	if(!board||dev->slot>=TPCI200_SLOT_COUNT)RET(EINVAL);
	tpci200_slot_mask(board,dev->slot,
		TPCI200_INT0_ENABLE|TPCI200_INT1_ENABLE,false);
	spinlock_lock(&board->lock);
	board->slots[dev->slot].device=NULL;
	board->slots[dev->slot].handler=NULL;
	board->slots[dev->slot].arg=NULL;
	spinlock_unlock(&board->lock);
	return 0;
}

static int tpci200_clockrate(ipack_device*dev){
	tpci200*board=tpci200_from_device(dev);
	uint16_t value;
	if(!board||dev->slot>=TPCI200_SLOT_COUNT)RET(ENODEV);
	value=tpci200_read_reg(board,TPCI200_CONTROL_BASE+dev->slot*2U);
	return value&TPCI200_CLOCK_32MHZ?32:8;
}

static int tpci200_set_clockrate(ipack_device*dev,int megahertz){
	tpci200*board=tpci200_from_device(dev);
	uint16_t value;
	if(!board||dev->slot>=TPCI200_SLOT_COUNT)RET(ENODEV);
	if(megahertz!=8&&megahertz!=32)RET(EINVAL);
	spinlock_lock(&board->lock);
	value=tpci200_read_reg(board,TPCI200_CONTROL_BASE+dev->slot*2U);
	if(megahertz==32)value|=TPCI200_CLOCK_32MHZ;
	else value&=~TPCI200_CLOCK_32MHZ;
	tpci200_write_reg(board,TPCI200_CONTROL_BASE+dev->slot*2U,value);
	spinlock_unlock(&board->lock);
	return 0;
}

static int tpci200_get_error(ipack_device*dev){
	tpci200*board=tpci200_from_device(dev);
	if(!board||dev->slot>=TPCI200_SLOT_COUNT)RET(ENODEV);
	return !!(tpci200_read_reg(board,TPCI200_STATUS)&
		(uint16_t)(0x0100U<<dev->slot));
}

static int tpci200_get_timeout(ipack_device*dev){
	tpci200*board=tpci200_from_device(dev);
	if(!board||dev->slot>=TPCI200_SLOT_COUNT)RET(ENODEV);
	return !!(tpci200_read_reg(board,TPCI200_STATUS)&
		(uint16_t)(0x1000U<<dev->slot));
}

static int tpci200_reset_timeout(ipack_device*dev){
	tpci200*board=tpci200_from_device(dev);
	if(!board||dev->slot>=TPCI200_SLOT_COUNT)RET(ENODEV);
	tpci200_write_reg(board,TPCI200_STATUS,(uint16_t)(0x1000U<<dev->slot));
	return 0;
}

static const ipack_bus_ops tpci200_bus_ops={
	.request_irq=tpci200_request_irq,
	.free_irq=tpci200_free_irq,
	.get_clockrate=tpci200_clockrate,
	.set_clockrate=tpci200_set_clockrate,
	.get_error=tpci200_get_error,
	.get_timeout=tpci200_get_timeout,
	.reset_timeout=tpci200_reset_timeout,
};

static int tpci200_probe(pci_dev*pci,const struct pci_device_id*id){
	tpci200*board;
	int vector,r;
	(void)id;
	if(!pci||!(pci->resource[TPCI200_INTERFACE_BAR].flags&PCI_RESOURCE_MEM)||
		!(pci->resource[TPCI200_IO_ID_INT_BAR].flags&PCI_RESOURCE_MEM)||
		!(pci->resource[TPCI200_MEM8_BAR].flags&PCI_RESOURCE_MEM)||
		!(pci->resource[TPCI200_MEM16_BAR].flags&PCI_RESOURCE_MEM))RET(ENODEV);
	if(!pci||!(board=zalloc(sizeof(*board))))RET(ENOMEM);
	board->pci=pci;
	spinlock_init(&board->lock);
	if((r=pci_enable_device(pci))!=0)goto fail;
	board->config=pci_iomap(pci,TPCI200_CFG_BAR);
	board->interface=pci_iomap(pci,TPCI200_INTERFACE_BAR);
	board->io_id_int=pci_iomap(pci,TPCI200_IO_ID_INT_BAR);
	board->mem16=pci_iomap(pci,TPCI200_MEM16_BAR);
	board->mem8=pci_iomap(pci,TPCI200_MEM8_BAR);
	if(!board->interface||!board->io_id_int||!board->mem16||!board->mem8){
		r=ENODEV;
		goto disable;
	}
	for(unsigned slot=0;slot<TPCI200_SLOT_COUNT;slot++)
		tpci200_write_reg(board,TPCI200_CONTROL_BASE+slot*2U,0);
	vector=pci_alloc_irq_vectors(pci,1,1,PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(vector!=1){r=vector<0?-vector:ENODEV;goto disable;}
	board->vectors_allocated=true;
	if((vector=pci_irq_vector(pci,0))<0){r=-vector;goto vectors;}
	board->irq=(unsigned)vector;
	if((r=irq_register(board->irq,tpci200_irq,board,"tpci200"))!=0)goto vectors;
	board->irq_registered=true;
	if(!(board->bus=ipack_bus_register(pci_dma_device(pci),TPCI200_SLOT_COUNT,
		&tpci200_bus_ops,board))){r=ENOMEM;goto irq;}
	pci_set_drvdata(pci,board);
	for(unsigned slot=0;slot<TPCI200_SLOT_COUNT;slot++){
		ipack_region regions[IPACK_SPACE_COUNT]={
			[IPACK_IO_SPACE]={
				.address=board->io_id_int+TPCI200_IO_OFFSET+
					slot*TPCI200_SLOT_REG_INTERVAL,
				.length=TPCI200_IO_SIZE,
			},
			[IPACK_ID_SPACE]={
				.address=board->io_id_int+TPCI200_ID_OFFSET+
					slot*TPCI200_SLOT_REG_INTERVAL,
				.length=TPCI200_ID_SIZE*2U,
			},
			[IPACK_INT_SPACE]={
				.address=board->io_id_int+TPCI200_INT_OFFSET+
					slot*TPCI200_SLOT_REG_INTERVAL,
				.length=TPCI200_INT_SIZE,
			},
			[IPACK_MEM8_SPACE]={
				.address=board->mem8+slot*TPCI200_MEM8_INTERVAL,
				.length=TPCI200_MEM8_SIZE,
			},
			[IPACK_MEM16_SPACE]={
				.address=board->mem16+slot*TPCI200_MEM16_INTERVAL,
				.length=TPCI200_MEM16_SIZE,
			},
		};
		board->slots[slot].device=ipack_device_create(board->bus,slot,regions);
	}
	irq_enable(board->irq);
	return 0;
irq:
	if(board->irq_registered){
		(void)irq_unregister_handler(board->irq,tpci200_irq,board);
		board->irq_registered=false;
	}
vectors:
	if(board->vectors_allocated)pci_free_irq_vectors(pci);
disable:
	pci_disable_device(pci);
fail:
	free(board);
	return r;
}

static int tpci200_quiesce(pci_dev*pci){
	tpci200*board=pci_get_drvdata(pci);
	int r;
	if(!board)return 0;
	if(board->irq_registered){
		irq_disable(board->irq);
		if((r=irq_unregister_handler(board->irq,tpci200_irq,board))!=0)return r;
		board->irq_registered=false;
	}
	if(board->bus){
		if((r=ipack_bus_unregister(board->bus))!=0)return r;
		board->bus=NULL;
	}
	return 0;
}

static void tpci200_remove(pci_dev*pci){
	tpci200*board=pci_get_drvdata(pci);
	if(!board)return;
	if(tpci200_quiesce(pci)!=0)return;
	if(board->vectors_allocated)pci_free_irq_vectors(pci);
	pci_set_drvdata(pci,NULL);
	pci_disable_device(pci);
	free(board);
}

static const struct pci_device_id tpci200_ids[]={
	{
		.vendor=TPCI200_VENDOR_ID,.device=TPCI200_DEVICE_ID,
		.subvendor=TPCI200_SUBVENDOR_ID,.subdevice=TPCI200_SUBDEVICE_ID,
	},
	{},
};

static pci_driver tpci200_driver={
	.name="tpci200",
	.id_table=tpci200_ids,
	.probe=tpci200_probe,
	.quiesce=tpci200_quiesce,
	.remove=tpci200_remove,
};

REGISTER_PCI_DRIVER(tpci200_driver);
