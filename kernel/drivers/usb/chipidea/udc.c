// SPDX-License-Identifier: LGPL-3.0-or-later
/* ChipIdea USB device controller and interrupt handling. */

#define TAG "chipidea-udc"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/core/of.h>
#include<kernel/usb/usb-gadget.h>
#include"udc.h"

#define CI_GADGET_NAME 32U
#define CI_IRQ_MASK (CI_USBSTS_UI|CI_USBSTS_UEI|CI_USBSTS_PCI|CI_USBSTS_URI|CI_USBSTS_SLI)

static ci_gadget*ci_gadget_from_usb(usb_gadget*gadget){
	return gadget?gadget->controller_data:NULL;
}

static int ci_gadget_nuke_all(ci_gadget*g,int status){
	int r=0;
	for(unsigned i=0;i<g->ep_count;i++){
		ci_gadget_ep*ep=&g->eps[i];
		int n;
		if(ep==g->ep0||!ep->controller||!ep->configured)continue;
		n=ci_udc_nuke(ep,status);
		if(n&&!r)r=n;
	}
	return r;
}

static int ci_gadget_stop_hardware(ci_gadget*g){
	ci_gadget_ep*ep=g->ep0;
	int n,r=0;
	g->active=false;
	if(g->irq_registered)irq_disable(g->ci->irq);
	(void)ci_udc_write_reg(g,CI_OP_USBINTR,0);
	(void)ci_udc_write_reg(g,CI_OP_USBCMD,0);
	(void)ci_udc_write_reg(g,CI_OP_ENDPTLISTADDR,0);
	n=ci_gadget_nuke_all(g,ESHUTDOWN);
	if(n)r=n;
	ci_udc_control_reset(g,false);
	if(ep){
		(void)ci_udc_set_halt(ep,false);
		ci_udc_ep_set_dir(ep,true);
		(void)ci_udc_set_halt(ep,false);
		ci_udc_ep_set_dir(ep,false);
	}
	spinlock_lock(&g->gadget.state_lock);
	g->gadget.speed=USB_SPEED_UNKNOWN;
	spinlock_unlock(&g->gadget.state_lock);
	ci_host_phy_stop(g->ci);
	return r;
}

static void ci_gadget_update_speed(ci_gadget*g){
	uint32_t value;
	bool high;
	value=ci_udc_read_reg(g,g->ci->lpm?CI_OP_DEVLC:CI_OP_PORTSC);
	high=!!(value&(g->ci->lpm?CI_DEVLC_PSPD:CI_PORTSC_HSP));
	spinlock_lock(&g->gadget.state_lock);
	g->gadget.speed=high?USB_SPEED_HIGH:USB_SPEED_FULL;
	spinlock_unlock(&g->gadget.state_lock);
}

static void ci_gadget_configure_ep0(ci_gadget*g){
	ci_gadget_ep*ep=g->ep0;
	if(!ep)return;
	ep->ep.maxpacket=CI_UDC_EP0_MAXPACKET;
	ep->ep.maxpacket_limit=CI_UDC_EP0_MAXPACKET;
	ep->configured=true;
	ci_udc_ep_set_dir(ep,false);
	(void)ci_udc_ep_hw_enable(ep);
	ci_udc_ep_set_dir(ep,true);
	(void)ci_udc_ep_hw_enable(ep);
	ci_udc_ep_set_dir(ep,false);
}

static void ci_gadget_bus_reset(ci_gadget*g){
	int r;
	g->active=false;
	usb_gadget_udc_reset(&g->gadget);
	(void)ci_gadget_nuke_all(g,ESHUTDOWN);
	ci_udc_control_reset(g,false);
	if((r=ci_core_device_reset(g->ci)))log_warn("device reset failed: %s",strerror(r));
	if((r=ci_udc_activate(g,true)))log_warn("endpoint list restore failed: %s",strerror(r));
	ci_gadget_configure_ep0(g);
	g->active=true;
	spinlock_lock(&g->gadget.state_lock);
	g->gadget.speed=USB_SPEED_UNKNOWN;
	spinlock_unlock(&g->gadget.state_lock);
}

static void ci_gadget_complete(ci_gadget*g){
	uint32_t complete=ci_udc_read_reg(g,CI_OP_ENDPTCOMPLETE);
	unsigned half=g->ep_count/2U;
	if(complete){
		(void)ci_udc_write_reg(g,CI_OP_ENDPTCOMPLETE,complete);
		for(unsigned bit=0;bit<32U;bit++){
			unsigned physical;
			ci_gadget_ep*ep;
			if(!(complete&BIT(bit)))continue;
			physical=bit>=16U?bit-(16U-half):bit;
			ep=ci_udc_ep_for_index(g,physical);
			if(ep)(void)ci_udc_complete_next(ep,0);
		}
	}
	if(ci_udc_read_reg(g,CI_OP_ENDPTSETUPSTAT)&BIT(0))
		(void)ci_udc_control_setup(g);
}

static irq_thread_ret ci_gadget_irq_hard(unsigned irq,void*arg){
	ci_gadget*g=arg;
	uint32_t status;
	uintn_t flags;
	(void)irq;
	if(unlikely(!g||!g->active||!g->irq_registered))return IRQ_THREAD_NONE;
	status=ci_udc_read_reg(g,CI_OP_USBSTS)&CI_IRQ_MASK;
	if(!status)return IRQ_THREAD_NONE;
	if(device_trace_probe_enabled(g->ci->dev)&&g->irq_trace_count++<32U)
		device_trace_probe_printf(g->ci->dev,
		"UDC IRQ status=%#x setup=%#x complete=%#x",status,
		ci_udc_read_reg(g,CI_OP_ENDPTSETUPSTAT),ci_udc_read_reg(g,CI_OP_ENDPTCOMPLETE));
	(void)ci_udc_write_reg(g,CI_OP_USBSTS,status);
	flags=spinlock_lock_irqsave(&g->lock);
	g->pending_status|=status;
	spinlock_unlock_irqrestore(&g->lock,flags);
	return IRQ_THREAD_WAKE;
}

static void ci_gadget_irq_thread(unsigned irq,void*arg){
	ci_gadget*g=arg;
	uint32_t status;
	uintn_t flags;
	(void)irq;
	flags=spinlock_lock_irqsave(&g->lock);
	status=g->pending_status;
	g->pending_status=0;
	spinlock_unlock_irqrestore(&g->lock,flags);
	if(!status||!g->active)return;
	if(status&CI_USBSTS_URI)ci_gadget_bus_reset(g);
	if(status&CI_USBSTS_PCI){
		ci_gadget_update_speed(g);
		if(g->gadget.suspended)usb_gadget_udc_resume(&g->gadget);
	}
	if(status&(CI_USBSTS_UI|CI_USBSTS_UEI))ci_gadget_complete(g);
	if(status&CI_USBSTS_SLI)usb_gadget_udc_suspend(&g->gadget);
}

static int ci_gadget_get_frame(usb_gadget*gadget){
	ci_gadget*g=ci_gadget_from_usb(gadget);
	if(!g||!g->active)RET(EINVAL);
	return (int)(ci_udc_read_reg(g,CI_OP_FRINDEX)&0x3fffU)>>3;
}

static int ci_gadget_wakeup(usb_gadget*gadget){
	ci_gadget*g=ci_gadget_from_usb(gadget);
	uint32_t value;
	if(!g||!g->active)RET(EINVAL);
	if(g->gadget.speed==USB_SPEED_UNKNOWN)return 0;
	if(!g->gadget.remote_wakeup)RET(ENOTSUP);
	value=ci_udc_read_reg(g,CI_OP_PORTSC);
	if(!(value&CI_PORTSC_SUSP))RET(EINVAL);
	return ci_udc_write_reg(g,CI_OP_PORTSC,value|CI_PORTSC_FPR);
}

static int ci_gadget_set_selfpowered(usb_gadget*gadget,bool selfpowered){
	(void)gadget;
	(void)selfpowered;
	return 0;
}

static int ci_gadget_vbus_session(usb_gadget*gadget,bool active){
	(void)gadget;
	(void)active;
	return 0;
}

static int ci_gadget_vbus_draw(usb_gadget*gadget,unsigned milliamps){
	(void)gadget;
	(void)milliamps;
	return 0;
}

static int ci_gadget_pullup(usb_gadget*gadget,bool connected){
	ci_gadget*g=ci_gadget_from_usb(gadget);
	uint32_t value;
	uintn_t flags;
	int r;
	if(unlikely(!g))RET(EINVAL);
	if(!connected){
		flags=spinlock_lock_irqsave(&g->lock);
		value=ci_udc_read_reg(g,CI_OP_USBCMD);
		(void)ci_udc_write_reg(g,CI_OP_USBCMD,value&~CI_USBCMD_RS);
		spinlock_unlock_irqrestore(&g->lock,flags);
		if(g->active){
			(void)ci_udc_control_reset(g,true);
			(void)ci_gadget_nuke_all(g,ESHUTDOWN);
		}
		return 0;
	}
	if(!g->active||!g->gadget.registered)RET(ENODEV);
	flags=spinlock_lock_irqsave(&g->lock);
	value=ci_udc_read_reg(g,CI_OP_USBCMD);
	r=ci_udc_write_reg(g,CI_OP_USBCMD,value|CI_USBCMD_RS);
	spinlock_unlock_irqrestore(&g->lock,flags);
	if(r)RET(EIO);
	if(device_trace_probe_enabled(g->ci->dev)){
		device_trace_probe_printf(g->ci->dev,
			"UDC pullup: command=%#x port=%#x mode=%#x",
			ci_udc_read_reg(g,CI_OP_USBCMD),ci_udc_read_reg(g,CI_OP_PORTSC),
			ci_udc_read_reg(g,CI_OP_USBMODE));
		device_trace_probe_printf(g->ci->dev,
			"ULPI at pullup: function=%#x power=%#x misc=%#x",
			ci_ulpi_read(g->ci,0x04),ci_ulpi_read(g->ci,0x88),ci_ulpi_read(g->ci,0x96));
	}
	usb_gadget_set_state(gadget,USB_STATE_POWERED);
	return 0;
}

static int ci_gadget_udc_start(usb_gadget*gadget,usb_gadget_driver*driver){
	ci_gadget*g=ci_gadget_from_usb(gadget);
	int r;
	(void)driver;
	if(unlikely(!g||!g->registered))RET(ENODEV);
	if((r=ci_core_device_mode(g->ci)))goto fail;
	if((r=ci_udc_activate(g,true)))goto fail;
	g->active=true;
	ci_gadget_configure_ep0(g);
	ci_udc_control_reset(g,false);
	if((r=ci_udc_write_reg(g,CI_OP_USBINTR,CI_IRQ_MASK)))goto fail;
	if(g->irq_registered)irq_enable(g->ci->irq);
	return 0;
fail:
	ci_gadget_stop_hardware(g);
	return r;
}

static int ci_gadget_udc_stop(usb_gadget*gadget){
	ci_gadget*g=ci_gadget_from_usb(gadget);
	if(unlikely(!g))RET(EINVAL);
	return ci_gadget_stop_hardware(g);
}

const usb_gadget_ops ci_gadget_ops={
	.get_frame=ci_gadget_get_frame,
	.wakeup=ci_gadget_wakeup,
	.set_selfpowered=ci_gadget_set_selfpowered,
	.vbus_session=ci_gadget_vbus_session,
	.vbus_draw=ci_gadget_vbus_draw,
	.pullup=ci_gadget_pullup,
	.udc_start=ci_gadget_udc_start,
	.udc_stop=ci_gadget_udc_stop,
};

static int ci_gadget_initialize_endpoints(ci_gadget*g){
	ci_gadget_ep*ep0;
	usb_ep*previous;
	unsigned half=g->ep_count/2U;
	ep0=ci_udc_ep_init_control(g,CI_UDC_EP0_MAXPACKET);
	if(!ep0)return errno?:ENOMEM;
	previous=&ep0->ep;
	for(unsigned number=1;number<half;number++)for(unsigned d=0;d<2;d++){
		ci_gadget_ep*ep=ci_udc_ep_init(g,number,d!=0,
			USB_ENDPOINT_XFER_BULK,512);
		if(!ep)return errno?:ENOMEM;
		previous->next=&ep->ep;
		previous=&ep->ep;
	}
	g->gadget.endpoints=ep0->ep.next;
	g->gadget.ep0=&ep0->ep;
	return 0;
}

int ci_gadget_register(device*dev,ci_hdrc*ci){
	ci_gadget*g;
	irq_type type;
	unsigned ep_count;
	int saved,r;
	if(unlikely(!dev||!ci||ci->gadget))RET(EINVAL);
	if((r=ci_core_hw_ep_count(ci,&ep_count)))return r;
	if(!(g=zalloc(sizeof(*g))))RET(ENOMEM);
	if((r=ci_udc_init(g,ci,dev,ep_count)))goto fail;
	g->gadget.name=g->gadget_name;
	snprintf(g->gadget_name,sizeof(g->gadget_name),"%s-gadget",
		dev->id[0]?dev->id:"chipidea");
	g->gadget.ops=&ci_gadget_ops;
	g->gadget.controller_data=g;
	g->gadget.max_speed=USB_SPEED_HIGH;
	g->gadget.lpm_capable=ci->lpm;
	if((r=ci_gadget_initialize_endpoints(g)))goto fail;
	if(!(g->ep0_data=usb_ep_alloc_request(g->gadget.ep0)))goto fail_nomem;
	if(!(g->ep0_status=usb_ep_alloc_request(g->gadget.ep0)))goto fail_nomem;
	if((r=of_irq_get(&dev->of,0,&ci->irq,&type)))goto fail;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(ci->irq,type)))goto fail;
	g->irq_registered=true;
	g->irq_thread=irq_request_threaded(ci->irq,ci_gadget_irq_hard,
		ci_gadget_irq_thread,g,g->gadget_name,TASK_PRIORITY_DEFAULT);
	if(!g->irq_thread){g->irq_registered=false;r=errno?:EIO;goto fail;}
	g->registered=true;
	if((r=usb_add_gadget_udc(dev,&g->gadget)))goto fail;
	dev_info(dev,"ChipIdea UDC ready with %u endpoints",g->ep_count);
	return 0;
fail_nomem:
	r=errno?:ENOMEM;
fail:
	saved=r;
	if(g->irq_registered){
		irq_free_threaded(g->irq_thread);
		g->irq_thread=NULL;
		g->irq_registered=false;
	}
	if(g->ep0_status)usb_ep_free_request(g->gadget.ep0,g->ep0_status);
	if(g->ep0_data)usb_ep_free_request(g->gadget.ep0,g->ep0_data);
	if(g->initialized&&(r=ci_udc_destroy(g)))return r;
	free(g);
	return saved;
}

int ci_gadget_unregister(device*dev,ci_hdrc*ci){
	ci_gadget*g=ci?ci->gadget:NULL;
	int r;
	(void)dev;
	if(!g)return 0;
	if(g->irq_registered)irq_disable(ci->irq);
	if(g->gadget.registered){
		if((r=usb_del_gadget_udc(&g->gadget)))return r;
		g->registered=false;
	}
	if(g->irq_registered){
		irq_free_threaded(g->irq_thread);
		g->irq_thread=NULL;
		g->irq_registered=false;
	}
	ci_udc_control_reset(g,false);
	(void)ci_gadget_nuke_all(g,ESHUTDOWN);
	if(g->ep0_status){
		usb_ep_free_request(g->gadget.ep0,g->ep0_status);
		g->ep0_status=NULL;
	}
	if(g->ep0_data){
		usb_ep_free_request(g->gadget.ep0,g->ep0_data);
		g->ep0_data=NULL;
	}
	if((r=ci_udc_destroy(g)))return r;
	ci->gadget=NULL;
	free(g);
	return 0;
}
