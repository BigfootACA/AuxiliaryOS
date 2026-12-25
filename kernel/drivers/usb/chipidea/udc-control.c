// SPDX-License-Identifier: LGPL-3.0-or-later
/* ChipIdea control endpoint setup, data and status phases. */

#define TAG "chipidea-control"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/usb/usb-gadget.h>
#include"udc.h"

#define CI_CONTROL_SETUP_POLL 100U

static int ci_control_stall(ci_gadget*g){
	ci_gadget_ep*ep=g?g->ep0:NULL;
	if(!ep)return EINVAL;
	ci_udc_ep_set_dir(ep,false);
	(void)ci_udc_set_halt(ep,true);
	ci_udc_ep_set_dir(ep,true);
	(void)ci_udc_set_halt(ep,true);
	ci_udc_ep_set_dir(ep,false);
	g->ep0_phase=CI_EP0_IDLE;
	g->ep0_setaddr=false;
	return 0;
}

static int ci_control_queue_data(ci_gadget*g,size_t length){
	ci_gadget_ep*ep=g?g->ep0:NULL;
	usb_request*request=g?g->ep0_data:NULL;
	if(unlikely(!g||!ep||!request))RET(EINVAL);
	ci_udc_ep_set_dir(ep,true);
	request->buf=g->ep0_response;
	request->length=MIN(length,(size_t)UINT16_MAX);
	request->actual=0;
	request->status=0;
	request->zero=request->length<g->ep0_host_length;
	request->short_not_ok=false;
	request->no_interrupt=false;
	request->complete=NULL;
	request->context=g;
	g->ep0_phase=CI_EP0_DATA;
	return usb_ep_queue(&ep->ep,request);
}

static int ci_control_queue_status(ci_gadget*g,bool direction_in){
	ci_gadget_ep*ep=g?g->ep0:NULL;
	usb_request*request=g?g->ep0_status:NULL;
	ci_request*ci_request=request?ci_request_from_usb(request):NULL;
	if(unlikely(!g||!ep||!request||!ci_request))RET(EINVAL);
	ci_udc_ep_set_dir(ep,direction_in);
	request->buf=NULL;
	request->length=0;
	request->actual=0;
	request->status=0;
	request->zero=false;
	request->short_not_ok=false;
	request->no_interrupt=false;
	request->complete=NULL;
	request->context=g;
	ci_request->set_address=g->ep0_setaddr;
	ci_request->address=g->ep0_address;
	g->ep0_phase=CI_EP0_STATUS;
	return usb_ep_queue(&ep->ep,request);
}

static void ci_control_nuke(ci_gadget*g,int status){
	ci_gadget_ep*ep=g?g->ep0:NULL;
	if(!ep)return;
	ci_udc_ep_set_dir(ep,false);
	(void)ci_udc_nuke(ep,status);
	ci_udc_ep_set_dir(ep,true);
	(void)ci_udc_nuke(ep,status);
	ci_udc_ep_set_dir(ep,false);
}

void ci_udc_control_reset(ci_gadget*g,bool complete_delayed){
	ci_gadget_ep*ep=g?g->ep0:NULL;
	if(!g||!ep)return;
	ci_control_nuke(g,ESHUTDOWN);
	if(complete_delayed)(void)usb_gadget_complete_delayed_status(&g->gadget,ECONNRESET);
	g->ep0_phase=CI_EP0_IDLE;
	g->ep0_host_length=0;
	g->ep0_response_length=0;
	g->ep0_setaddr=false;
	g->ep0_address=0;
}

static int ci_control_read_setup(ci_gadget*g,usb_ctrlrequest*setup){
	uint32_t value;
	uintn_t flags;
	if(unlikely(!g||!setup||!g->ep0))RET(EINVAL);
	for(unsigned i=0;i<CI_CONTROL_SETUP_POLL;i++){
		flags=spinlock_lock_irqsave(&g->lock);
		value=ci_udc_read_reg(g,CI_OP_USBCMD);
		(void)ci_udc_write_reg(g,CI_OP_USBCMD,value|CI_USBCMD_SUTW);
		memcpy(setup,(const void*)&g->qh[0].setup,sizeof(*setup));
		value=ci_udc_read_reg(g,CI_OP_USBCMD);
		(void)ci_udc_write_reg(g,CI_OP_USBCMD,value&~CI_USBCMD_SUTW);
		spinlock_unlock_irqrestore(&g->lock,flags);
		if(value&CI_USBCMD_SUTW)return 0;
		cpu_relax();
	}
	RET(ETIMEDOUT);
}

int ci_udc_control_setup(ci_gadget*g){
	usb_ctrlrequest setup;
	ci_gadget_ep*ep=g?g->ep0:NULL;
	uint16_t value,index,length;
	size_t response_length=0;
	bool internal=false;
	int pending=0,r;
	if(unlikely(!g||!ep||!g->active||!g->gadget.registered))RET(ESHUTDOWN);
	if((r=ci_control_read_setup(g,&setup)))return r;
	(void)ci_udc_write_reg(g,CI_OP_ENDPTSETUPSTAT,BIT(0));
	ci_udc_control_reset(g,true);
	value=usb_get_le16(&setup.wValue);
	index=usb_get_le16(&setup.wIndex);
	length=usb_get_le16(&setup.wLength);
	g->setup_count++;
	if(g->setup_count<=16U)device_trace_probe_printf(g->ci->dev,
		"EP0 setup %u: type=%#x request=%#x value=%#x index=%#x length=%u",
		g->setup_count,setup.bRequestType,setup.bRequest,value,index,length);
	g->ep0_host_length=length;
	if((setup.bRequestType&USB_TYPE_MASK)==USB_TYPE_STANDARD&&
	   setup.bRequest==USB_REQ_SET_ADDRESS){
		if(setup.bRequestType!=(USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE)||
		   index||length||value>127U)return ci_control_stall(g);
		g->ep0_address=(uint8_t)value;
		g->ep0_setaddr=true;
		if((r=ci_control_queue_status(g,true)))return ci_control_stall(g);
		return 0;
	}
	ci_udc_ep_set_dir(ep,length?!!(setup.bRequestType&USB_DIR_IN):true);
	g->ep0_phase=length?CI_EP0_DATA:CI_EP0_STATUS;
	r=usb_gadget_dispatch_setup(&g->gadget,&setup,g->ep0_response,
		sizeof(g->ep0_response),&response_length,&internal);
	g->ep0_response_length=response_length;
	if(r==USB_GADGET_DELAYED_STATUS){
		if(length)return ci_control_stall(g);
		ci_udc_ep_set_dir(ep,true);
		g->ep0_phase=CI_EP0_DELAYED;
		return 0;
	}
	if(r)return ci_control_stall(g);
	if(internal&&length){
		if(!(setup.bRequestType&USB_DIR_IN))return ci_control_stall(g);
		if((r=ci_control_queue_data(g,response_length)))return ci_control_stall(g);
		return 0;
	}
	if(internal)return ci_control_queue_status(g,true)?ci_control_stall(g):0;
	if(ci_udc_ep_idle(ep,&pending)){
		if(length)return ci_control_stall(g);
		if((r=ci_control_queue_status(g,true)))return ci_control_stall(g);
	}
	return 0;
}

void ci_udc_control_request_done(ci_gadget*g,ci_request*request,int status){
	bool status_in;
	if(unlikely(!g||!request))return;
	// a cancelled transfer has no status phase, and the next SETUP must not find a stall
	if(status==ECONNRESET||status==ESHUTDOWN)return;
	if(status){
		(void)ci_control_stall(g);
		return;
	}
	if(request->control_data){
		status_in=!request->direction_in;
		if(ci_control_queue_status(g,status_in))(void)ci_control_stall(g);
		return;
	}
	if(!request->control_status)return;
	if(request->set_address){
		(void)ci_udc_write_reg(g,CI_OP_DEVICEADDR,
			(uint32_t)request->address<<25);
		if(request->address)
			usb_gadget_set_state(&g->gadget,USB_STATE_ADDRESS);
	}
	if(g->gadget.delayed_status_pending)
		(void)usb_gadget_complete_delayed_status(&g->gadget,0);
	g->ep0_phase=CI_EP0_IDLE;
	g->ep0_setaddr=false;
}
