#define TAG "dwc3-gadget"
#include"gadget-controller.h"
#include<kernel/time/timer.h>

#define DWC3_HANDOFF_TIMEOUT_MS           100U
/* Linux allows the core this long to halt after RUN_STOP is cleared. */
#define DWC3_HANDOFF_HALT_TIMEOUT_MS      500U
#define DWC3_XHCI_USBCMD_RS               BIT(0)
#define DWC3_XHCI_USBCMD_INTE             BIT(2)
#define DWC3_XHCI_USBSTS_HCH              BIT(0)

static spinlock dwc3_handoff_lock=spinlock_initiator;
static dwc3_gadget*dwc3_handoff_gadgets;

static int dwc3_handoff_poll(uint8_t*reg,uint32_t mask){
	uint64_t deadline=timer_read_milliseconds()+DWC3_HANDOFF_TIMEOUT_MS;
	for(;;){
		uint32_t value=mmio_read32(reg);
		if(value==UINT32_MAX)return ENODEV;
		if(value&mask)return 0;
		if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		cpu_relax();
	}
}

/* MMIO only with bounded polling: runs with all tasks frozen. */
int dwc3_handoff_halt(void*base,size_t length){
	uint8_t*regs=base;
	uint32_t gctl,dctl,phy;
	unsigned prtcap,caplength;
	int r;
	if(unlikely(!regs||length<DWC3_DSTS+4U))return EINVAL;
	if((gctl=mmio_read32(regs+DWC3_GCTL))==UINT32_MAX)return ENODEV;
	mmio_write32(regs+DWC3_GEVNTSIZ(0),mmio_read32(regs+DWC3_GEVNTSIZ(0))|DWC3_GEVNTSIZ_INTMASK);
	prtcap=DWC3_GCTL_PRTCAP(gctl);
	if(prtcap==DWC3_GCTL_PRTCAP_HOST){
		caplength=mmio_read32(regs)&0xffU;
		if(caplength<0x20U||caplength>length-8U)return EPROTO;
		mmio_write32(
			regs+caplength,
			mmio_read32(regs+caplength)&~(DWC3_XHCI_USBCMD_RS|DWC3_XHCI_USBCMD_INTE)
		);
		return dwc3_handoff_poll(regs+caplength+4U,DWC3_XHCI_USBSTS_HCH);
	}
	/* No further device events into the event buffer. */
	mmio_write32(regs+DWC3_DEVTEN,0);
	dctl=mmio_read32(regs+DWC3_DCTL);
	if(!(dctl&DWC3_DCTL_RUN_STOP)&&prtcap!=DWC3_GCTL_PRTCAP_DEVICE)return 0;
	/* A suspended USB2 PHY can keep the core from halting. */
	phy=mmio_read32(regs+DWC3_GUSB2PHYCFG(0));
	mmio_write32(regs+DWC3_GUSB2PHYCFG(0),phy&~(DWC3_GUSB2PHYCFG_SUSPHY|DWC3_GUSB2PHYCFG_ENBLSLPM));
	mmio_write32(regs+DWC3_DCTL,dctl&~(DWC3_DCTL_RUN_STOP|DWC3_DCTL_ULSTCHNGREQ_MASK));
	r=dwc3_handoff_poll(regs+DWC3_DSTS,DWC3_DSTS_DEVCTRLHLT);
	mmio_write32(regs+DWC3_GUSB2PHYCFG(0),phy);
	return r;
}

static void dwc3_handoff_discard_events(uint8_t*regs){
	uint32_t count=mmio_read32(regs+DWC3_GEVNTCOUNT(0))&DWC3_GEVNTCOUNT_MASK;
	if(count)mmio_write32(regs+DWC3_GEVNTCOUNT(0),count);
}

/*
 * Like Linux soft disconnect: end active transfers so the core can halt,
 * and keep freeing event buffer space, as the event worker is frozen.
 */
static int dwc3_handoff_halt_device(dwc3_gadget*g){
	uint8_t*regs=g->base;
	uint32_t gctl,dctl,phy;
	uint64_t deadline;
	if(unlikely(!regs||g->length<DWC3_DSTS+4U))return EINVAL;
	if((gctl=mmio_read32(regs+DWC3_GCTL))==UINT32_MAX)return ENODEV;
	if(DWC3_GCTL_PRTCAP(gctl)!=DWC3_GCTL_PRTCAP_DEVICE)return dwc3_handoff_halt(g->base,g->length);
	mmio_write32(regs+DWC3_GEVNTSIZ(0),mmio_read32(regs+DWC3_GEVNTSIZ(0))|DWC3_GEVNTSIZ_INTMASK);
	mmio_write32(regs+DWC3_DEVTEN,0);
	phy=mmio_read32(regs+DWC3_GUSB2PHYCFG(0));
	mmio_write32(regs+DWC3_GUSB2PHYCFG(0),phy&~(DWC3_GUSB2PHYCFG_SUSPHY|DWC3_GUSB2PHYCFG_ENBLSLPM));
	for(unsigned i=0;i<g->num_eps&&i<DWC3_MAX_ENDPOINTS;i++){
		dwc3_ep*ep=&g->eps[i];
		if(!ep->transfer_started||(!ep->resource_index&&ep->physical!=0U))continue;
		mmio_write32(regs+DWC3_DEPCMDPAR0(ep->physical),0);
		mmio_write32(regs+DWC3_DEPCMDPAR1(ep->physical),0);
		mmio_write32(regs+DWC3_DEPCMDPAR2(ep->physical),0);
		mmio_write32(regs+DWC3_DEPCMD(ep->physical),DWC3_DEPCMD_ENDTRANSFER|DWC3_DEPCMD_HIPRI_FORCERM|
			     DWC3_DEPCMD_PARAM(ep->resource_index)|DWC3_DEPCMD_CMDACT);
		deadline=timer_read_milliseconds()+DWC3_HANDOFF_TIMEOUT_MS;
		while(mmio_read32(regs+DWC3_DEPCMD(ep->physical))&DWC3_DEPCMD_CMDACT){
			if(timer_read_milliseconds()>=deadline)break;
			cpu_relax();
		}
	}
	dwc3_handoff_discard_events(regs);
	dctl=mmio_read32(regs+DWC3_DCTL);
	mmio_write32(regs+DWC3_DCTL,dctl&~(DWC3_DCTL_RUN_STOP|DWC3_DCTL_ULSTCHNGREQ_MASK));
	deadline=timer_read_milliseconds()+DWC3_HANDOFF_HALT_TIMEOUT_MS;
	int r=ETIMEDOUT;
	for(;;){
		uint32_t dsts=mmio_read32(regs+DWC3_DSTS);
		if(dsts==UINT32_MAX){
			r=ENODEV;
			break;
		}
		if(dsts&DWC3_DSTS_DEVCTRLHLT){
			r=0;
			break;
		}
		if(timer_read_milliseconds()>=deadline)break;
		dwc3_handoff_discard_events(regs);
		cpu_relax();
	}
	mmio_write32(regs+DWC3_GUSB2PHYCFG(0),phy);
	return r;
}

static int dwc3_gadget_handoff_stop(device*dev){
	dwc3_gadget*g;
	uintn_t flags=spinlock_lock_irqsave(&dwc3_handoff_lock);
	for(g=dwc3_handoff_gadgets;g&&g->dma_dev!=dev;g=g->handoff_next);
	spinlock_unlock_irqrestore(&dwc3_handoff_lock,flags);
	if(unlikely(!g))return ENODEV;
	/*
	 * A boot debugger programs the controller now; halting it would cut its
	 * link, and so would an IOMMU closing the streams of a stopped device.
	 */
	if(__atomic_load_n(&g->yielded,__ATOMIC_ACQUIRE)){
		__atomic_store_n(&dev->dma_handoff_retained,true,__ATOMIC_RELEASE);
		return 0;
	}
	return dwc3_handoff_halt_device(g);
}

static void dwc3_handoff_unlink(dwc3_gadget*g){
	dwc3_gadget**at;
	uintn_t flags=spinlock_lock_irqsave(&dwc3_handoff_lock);
	for(at=&dwc3_handoff_gadgets;*at&&*at!=g;at=&(*at)->handoff_next);
	if(*at)*at=g->handoff_next;
	g->handoff_next=NULL;
	spinlock_unlock_irqrestore(&dwc3_handoff_lock,flags);
}

/* The DMA buffers belong to dma_dev, which may be the glue parent. */
int dwc3_gadget_handoff_register(dwc3_gadget*g){
	uintn_t flags;
	int r;
	if(unlikely(!g||!g->dma_dev))return EINVAL;
	flags=spinlock_lock_irqsave(&dwc3_handoff_lock);
	g->handoff_next=dwc3_handoff_gadgets;
	dwc3_handoff_gadgets=g;
	spinlock_unlock_irqrestore(&dwc3_handoff_lock,flags);
	if((r=device_dma_handoff_register(&g->handoff,g->dma_dev,dwc3_gadget_handoff_stop))!=0){
		dwc3_handoff_unlink(g);
		memzero(&g->handoff,sizeof(g->handoff));
	}
	return r;
}

int dwc3_gadget_handoff_unregister(dwc3_gadget*g){
	int r;
	if(!g||!g->handoff.dev)return 0;
	if((r=device_dma_handoff_unregister(&g->handoff))!=0)return r;
	dwc3_handoff_unlink(g);
	return 0;
}

device*dwc3_gadget_dma_device(const dwc3_gadget*g){
	return g?g->dma_dev:NULL;
}

void dwc3_gadget_set_yielded(dwc3_gadget*g,bool yielded){
	if(!g)return;
	__atomic_store_n(&g->yielded,yielded,__ATOMIC_RELEASE);
	if(!yielded&&g->dma_dev)__atomic_store_n(&g->dma_dev->dma_handoff_retained,false,__ATOMIC_RELEASE);
}
