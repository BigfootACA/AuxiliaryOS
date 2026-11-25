#define TAG "dwc3-gadget"
#include"gadget-controller.h"
#include<kernel/tty/serial.h>
#include<kernel/power/power_supply.h>
#include<kernel/time/timer.h>

static void dwc3_write_dcfg_locked(dwc3_gadget*g,uint32_t speed);
static uint32_t dwc3_restart_speed(const dwc3_gadget*g,uint32_t speed);

static uint32_t dwc3_set_run_stop_locked(dwc3_gadget*g,bool run){
	uint32_t dctl;
	uint32_t phy,saved_phy=0;
	if(dwc3_offset_valid(g,DWC3_GUSB2PHYCFG(0))){
		phy=dwc3_readl(g,DWC3_GUSB2PHYCFG(0));
		saved_phy=phy&(DWC3_GUSB2PHYCFG_SUSPHY|DWC3_GUSB2PHYCFG_ENBLSLPM);
		if(saved_phy)dwc3_writel(g,DWC3_GUSB2PHYCFG(0),phy&~saved_phy);
	}
	dctl=dwc3_readl(g,DWC3_DCTL);
	if(run)dctl|=DWC3_DCTL_RUN_STOP;else dctl&=~DWC3_DCTL_RUN_STOP;
	dwc3_writel(g,DWC3_DCTL,dctl);
	return saved_phy;
}

static int dwc3_wait_run_stop(dwc3_gadget*g,bool run,bool poll_events){
	uint32_t expected=run?0:DWC3_DSTS_DEVCTRLHLT;
	for(unsigned i=0;i<DWC3_RUN_STOP_TIMEOUT_US;i++){
		if((dwc3_readl(g,DWC3_DSTS)&DWC3_DSTS_DEVCTRLHLT)==expected)return 0;
		if(poll_events)(void)dwc3_irq_handler(g->irq,g);
		usleep(1);
	}
	return ETIMEDOUT;
}

static void dwc3_restore_phy_locked(dwc3_gadget*g,uint32_t saved_phy){
	if(saved_phy){
		uint32_t phy=dwc3_readl(g,DWC3_GUSB2PHYCFG(0));
		dwc3_writel(g,DWC3_GUSB2PHYCFG(0),phy|saved_phy);
	}
}

int dwc3_run_stop_locked(dwc3_gadget*g,bool run){
	uint32_t expected=run?0:DWC3_DSTS_DEVCTRLHLT;
	if(g->running==run&&(dwc3_readl(g,DWC3_DSTS)&DWC3_DSTS_DEVCTRLHLT)==expected&&
	   !!(dwc3_readl(g,DWC3_DCTL)&DWC3_DCTL_RUN_STOP)==run)return 0;
	uint32_t saved_phy=dwc3_set_run_stop_locked(g,run);
	int r=dwc3_wait_run_stop(g,run,false);
	if(!r)g->running=run;
	dwc3_restore_phy_locked(g,saved_phy);
	return r;
}

int dwc3_quiesce_locked(dwc3_gadget*g,uintn_t*flags){
	int r;
	g->stopping=true;
	for(unsigned i=2;i<g->num_eps;i++)if((r=dwc3_end_transfer_locked(&g->eps[i],true))){
		g->stopping=false;
		return r;
	}
	uint32_t saved_phy=dwc3_set_run_stop_locked(g,false);
	/* Drain masked events while waiting for HALT without holding the lock. */
	spinlock_unlock_irqrestore(&g->lock,*flags);
	r=dwc3_wait_run_stop(g,false,true);
	*flags=spinlock_lock_irqsave(&g->lock);
	dwc3_restore_phy_locked(g,saved_phy);
	if(!r)g->running=false;
	else g->stopping=false;
	return r;
}

static int dwc3_gadget_get_frame_op(usb_gadget*gadget){
	dwc3_gadget*g=dwc3_from_usb_gadget(gadget);
	uintn_t flags;
	int frame;
	if(unlikely(!g))RET(EINVAL);
	flags=spinlock_lock_irqsave(&g->lock);
	frame=g->active?(int)DWC3_DSTS_SOFFN(dwc3_readl(g,DWC3_DSTS)):ENODEV;
	spinlock_unlock_irqrestore(&g->lock,flags);
	return frame;
}

static int dwc3_gadget_wakeup_op(usb_gadget*gadget){
	dwc3_gadget*g=dwc3_from_usb_gadget(gadget);
	uint32_t dctl;
	uintn_t flags;
	int r=ETIMEDOUT;
	if(unlikely(!g))RET(EINVAL);
	flags=spinlock_lock_irqsave(&g->lock);
	if(!g->active||!g->running||!g->connected)r=ESHUTDOWN;
	else if(!g->suspended||!gadget->remote_wakeup)r=EACCES;
	else if(
		g->link_state!=DWC3_LINK_STATE_U1&&g->link_state!=DWC3_LINK_STATE_U2&&
		g->link_state!=DWC3_LINK_STATE_U3&&g->link_state!=DWC3_LINK_STATE_RX_DET&&g->link_state!=DWC3_LINK_STATE_RESET
	)r=EINVAL;
	else{
		dctl=dwc3_readl(g,DWC3_DCTL)&~DWC3_DCTL_ULSTCHNGREQ_MASK;
		dwc3_writel(g,DWC3_DCTL,dctl|DWC3_DCTL_ULSTCHNGREQ(DWC3_LINK_STATE_RECOVERY));
		for(unsigned i=0;i<10000U;i++){
			unsigned state=DWC3_DSTS_USBLNKST(dwc3_readl(g,DWC3_DSTS));
			if(state==DWC3_LINK_STATE_U0||state==DWC3_LINK_STATE_RESUME){
				g->link_state=(uint8_t)state;
				r=0;
				break;
			}
			usleep(1);
		}
		if(!r&&!dwc3_revision_at_least(g,0x194aU)){
			dctl=dwc3_readl(g,DWC3_DCTL)&~DWC3_DCTL_ULSTCHNGREQ_MASK;
			dwc3_writel(g,DWC3_DCTL,dctl);
		}
	}
	spinlock_unlock_irqrestore(&g->lock,flags);
	return r;
}

static int dwc3_gadget_set_selfpowered_op(usb_gadget*gadget,bool selfpowered){
	(void)gadget;(void)selfpowered;
	return 0;
}

static int dwc3_gadget_vbus_session_op(usb_gadget*gadget,bool active){
	dwc3_gadget*g=dwc3_from_usb_gadget(gadget);
	uintn_t flags;
	int r=0;
	if(unlikely(!g))RET(EINVAL);
	flags=spinlock_lock_irqsave(&g->lock);
	if(!active&&(g->vbus_active||!g->vbus_reported)&&
	   !g->connected&&!g->disconnecting&&!g->command_fault)
		r=dwc3_rearm_superspeed_locked(g);
	g->vbus_active=active;
	g->vbus_reported=true;
	spinlock_unlock_irqrestore(&g->lock,flags);
	return r;
}

/* Like Linux, usb-psy-name names the charger; without it any USB charger may listen. */
static int dwc3_gadget_vbus_draw_op(usb_gadget*gadget,unsigned milliamps){
	dwc3_gadget*g=dwc3_from_usb_gadget(gadget);
	const char*target=NULL;
	int length=0;
	if(unlikely(!g))RET(EINVAL);
	fdt tree=of_node_get_fdt(&g->dev->of);
	if(tree)target=fdt_getprop(tree,g->dev->of.node,"usb-psy-name",&length);
	if(target&&(length<=1||target[length-1]))target=NULL;
	power_supply_usb_grant(target,milliamps);
	return 0;
}

int dwc3_restart_locked(dwc3_gadget*g){
	unsigned retries=dwc3_classic(g)?1000U:10U;
	unsigned delay=dwc3_classic(g)?1U:20000U;
	uint32_t count;
	uint32_t saved_phy;
	uint32_t speed;
	uint32_t dcfg;
	int r;
	speed=dwc3_restart_speed(g,dwc3_readl(g,DWC3_DCFG)&DWC3_DCFG_SPEED_MASK);
	saved_phy=dwc3_set_run_stop_locked(g,false);
	dwc3_writel(g,DWC3_DCTL,dwc3_readl(g,DWC3_DCTL)|DWC3_DCTL_CSFTRST);
	while(dwc3_readl(g,DWC3_DCTL)&DWC3_DCTL_CSFTRST){
		if(!retries--){
			dwc3_restore_phy_locked(g,saved_phy);
			return ETIMEDOUT;
		}
		usleep(delay);
	}
	if((g->snpsid>>16)==0x3331U&&g->revision<0x190aU)usleep(50000);
	dwc3_restore_phy_locked(g,saved_phy);
	dwc3_writel(g,DWC3_DEVTEN,0);
	dwc3_writel(g,DWC3_DALEPENA,0);
	dwc3_writel(g,DWC3_GEVNTSIZ(0),DWC3_GEVNTSIZ_INTMASK|DWC3_EVENT_BUFFER_SIZE);
	dwc3_writel(g,DWC3_GEVNTADRLO(0),dwc3_dma_low(g->event_dma));
	dwc3_writel(g,DWC3_GEVNTADRHI(0),dwc3_dma_high(g->event_dma));
	spinlock_lock(&g->event_lock);
	count=dwc3_readl(g,DWC3_GEVNTCOUNT(0))&DWC3_GEVNTCOUNT_MASK;
	if(count)dwc3_writel(g,DWC3_GEVNTCOUNT(0),count);
	dwc3_setup_event_moderation(g);
	g->event_pos=0;g->event_count=0;
	__atomic_store_n(&g->event_pending,false,__ATOMIC_RELEASE);
	__atomic_store_n(&g->event_fault,false,__ATOMIC_RELEASE);
	spinlock_unlock(&g->event_lock);
	for(unsigned i=0;i<g->num_eps;i++)g->eps[i].hw_enabled=false;
	dwc3_write_dcfg_locked(g,speed);
	dwc3_clear_tx_fifos_locked(g);
	r=dwc3_configure_endpoints_locked(g);
	if(!r)g->needs_restart=false;
	return r;
}

int dwc3_recover_command_engine_locked(dwc3_gadget*g,dwc3_request**head,dwc3_request**tail){
	usb_endpoint_descriptor descriptor={
		.bLength=sizeof(descriptor),
		.bDescriptorType=USB_DT_ENDPOINT,
		.bmAttributes=USB_ENDPOINT_XFER_CONTROL,
	};
	uint16_t packet=g->gadget.speed>=USB_SPEED_SUPER?512U:64U;
	int r;
	if(!g->active||g->stopping||g->destroying||!g->command_fault||g->command_recovery_failed)
		RET(ESHUTDOWN);
	g->command_recovering=true;
	g->command_recovery_failed=true;
	g->stopping=true;
	dwc3_writel(g,DWC3_DEVTEN,0);
	dwc3_writel(g,DWC3_GEVNTSIZ(0),DWC3_GEVNTSIZ_INTMASK|DWC3_GEVNTSIZ_SIZE(DWC3_EVENT_BUFFER_SIZE));
	g->connected=false;
	g->suspended=false;
	g->ep0_state=DWC3_EP0_UNCONNECTED;
	g->setup_generation++;
	dwc3_force_detach_all_locked(g,head,tail);
	g->command_fault=false;
	if((r=dwc3_restart_locked(g))!=0)goto fail;
	descriptor.wMaxPacketSize=usb_cpu_to_le16(packet);
	descriptor.bEndpointAddress=0;
	if((r=dwc3_hw_enable_ep_locked(&g->eps[0],&descriptor,NULL,DWC3_DEPCFG_ACTION_MODIFY))!=0)goto fail;
	descriptor.bEndpointAddress=USB_DIR_IN;
	if((r=dwc3_hw_enable_ep_locked(&g->eps[1],&descriptor,NULL,DWC3_DEPCFG_ACTION_MODIFY))!=0)goto fail;
	g->eps[0].ep.maxpacket=g->eps[1].ep.maxpacket=packet;
	if((r=dwc3_ep0_arm_setup_locked(g))!=0)goto fail;
	if((r=dwc3_run_stop_locked(g,true))!=0)goto fail;
	dwc3_writel(g,DWC3_DEVTEN,dwc3_event_enable_mask(g));
	dwc3_writel(g,DWC3_GEVNTSIZ(0),DWC3_GEVNTSIZ_SIZE(DWC3_EVENT_BUFFER_SIZE));
	g->connected=true;
	g->command_recovery_failed=false;
	g->stopping=false;
	g->command_recovering=false;
	return 0;
fail:
	g->command_fault=true;
	__atomic_store_n(&g->event_fault,true,__ATOMIC_RELEASE);
	g->stopping=false;
	g->command_recovering=false;
	return r;
}

static int dwc3_gadget_pullup_op(usb_gadget*gadget,bool connected){
	dwc3_gadget*g=dwc3_from_usb_gadget(gadget);
	dwc3_request*done=NULL,*tail=NULL;
	uintn_t flags;
	bool prepared=false,quiesced=false;
	int r=0,deferred;
	if(unlikely(!g))RET(EINVAL);
	if(!connected&&g->event_worker==task_current())return EDEADLK;
	flags=spinlock_lock_irqsave(&g->lock);
	/* a soft reconnect's pull-down: anything the host did since its claim cancels it */
	if(g->setup_watch_expect){
		g->setup_watch_expect=false;
		if(!connected&&g->setup_watch_gen!=g->setup_watch_claim_gen){
			spinlock_unlock_irqrestore(&g->lock,flags);
			return ECANCELED;
		}
	}
	g->pullup_wanted=connected;
	if(!g->active||g->activating||g->stopping)goto out;
	if(connected){
		if(!g->bound){
			r=ENODEV;
			goto out;
		}
		if(!g->running){
			if(g->needs_restart&&(r=dwc3_restart_locked(g)))goto out;
			r=dwc3_ep0_arm_setup_locked(g);
			prepared=!r;
		}else r=dwc3_run_stop_locked(g,true);
	}else if(g->running||g->connected){
		if((r=dwc3_quiesce_locked(g,&flags)))goto out;
		quiesced=true;
		/* DSTS confirmed halt, so no DMA transaction can remain in flight. */
		for(unsigned i=0;i<g->num_eps;i++){
			g->eps[i].transfer_started=false;
			g->eps[i].resource_index=0;
		}
		if((r=dwc3_detach_all_locked(g,ESHUTDOWN,&done,&tail))!=0)goto out;
		dwc3_writel(g,DWC3_DCTL,dwc3_readl(g,DWC3_DCTL)&~(
			DWC3_DCTL_INITU1ENA|DWC3_DCTL_INITU2ENA|DWC3_DCTL_ACCEPTU1ENA|DWC3_DCTL_ACCEPTU2ENA));
		dwc3_writel(g,DWC3_DEVTEN,0);
		dwc3_writel(g,DWC3_GEVNTSIZ(0),DWC3_GEVNTSIZ_INTMASK|DWC3_EVENT_BUFFER_SIZE);
		g->needs_restart=true;
		g->connected=false;
		g->suspended=false;
		g->ep0_state=DWC3_EP0_UNCONNECTED;
		g->setup_generation++;
	}
out:
	spinlock_unlock_irqrestore(&g->lock,flags);
	dwc3_finish_requests(g,done);
	if((deferred=dwc3_retry_deferred_dma(g)))
		dev_warn(g->dev,"DWC3 pull-up deferred DMA retirement failed: %s",strerror(deferred));
	if(!r&&!connected)r=dwc3_stop_event_worker(g);
	if(quiesced&&!r){
		flags=spinlock_lock_irqsave(&g->lock);
		g->stopping=false;
		spinlock_unlock_irqrestore(&g->lock,flags);
	}
	if(!r&&prepared){
		r=dwc3_start_event_worker(g);
		if(!r){
			flags=spinlock_lock_irqsave(&g->lock);
			dwc3_writel(g,DWC3_DEVTEN,dwc3_event_enable_mask(g));
			dwc3_writel(g,DWC3_GEVNTSIZ(0),DWC3_EVENT_BUFFER_SIZE);
			r=dwc3_run_stop_locked(g,true);
			spinlock_unlock_irqrestore(&g->lock,flags);
		}
		uint32_t dsts=dwc3_readl(g,DWC3_DSTS);
		dev_debug(g->dev,
			"DWC3 pullup status %d DSTS %#x link %u USB%u speed %u events %#x",
			r,dsts,DWC3_DSTS_USBLNKST(dsts),
			DWC3_DSTS_CONNECTSPD(dsts)>=DWC3_DSTS_SUPERSPEED?3U:2U,
			DWC3_DSTS_CONNECTSPD(dsts),dwc3_readl(g,DWC3_GEVNTCOUNT(0)));
	}
	return r;
}

static int dwc3_gadget_udc_start_op(usb_gadget*gadget,usb_gadget_driver*driver){
	dwc3_gadget*g=dwc3_from_usb_gadget(gadget);
	uintn_t flags;
	if(unlikely(!g||!driver))RET(EINVAL);
	flags=spinlock_lock_irqsave(&g->lock);
	if(g->destroying){
		spinlock_unlock_irqrestore(&g->lock,flags);
		RET(ENODEV);
	}
	g->bound=true;
	dwc3_setup_watch_open_locked(g);
	spinlock_unlock_irqrestore(&g->lock,flags);
	return 0;
}

static int dwc3_gadget_udc_stop_op(usb_gadget*gadget){
	dwc3_gadget*g=dwc3_from_usb_gadget(gadget);
	dwc3_request*done=NULL,*tail=NULL;
	uintn_t flags;
	int r=0;
	if(unlikely(!g))RET(EINVAL);
	/* the core calls this without its lock: a reconnect in flight finishes first */
	dwc3_setup_watch_stop(g);
	flags=spinlock_lock_irqsave(&g->lock);
	if(g->activating){
		dwc3_setup_watch_resume_locked(g);
		spinlock_unlock_irqrestore(&g->lock,flags);
		RET(EBUSY);
	}
	if(g->active){
		if((r=dwc3_run_stop_locked(g,false))!=0)goto out;
		for(unsigned i=0;i<g->num_eps;i++){
			g->eps[i].transfer_started=false;
			g->eps[i].resource_index=0;
		}
		if((r=dwc3_detach_all_locked(g,ESHUTDOWN,&done,&tail))!=0)goto out;
		g->connected=false;
		g->ep0_state=DWC3_EP0_UNCONNECTED;
		g->setup_generation++;
	}
	g->bound=false;
	g->pullup_wanted=false;
	g->needs_restart=g->active;
out:
	/* the core keeps the binding when this fails */
	if(r)dwc3_setup_watch_resume_locked(g);
	spinlock_unlock_irqrestore(&g->lock,flags);
	dwc3_finish_requests(g,done);
	if(!r)r=dwc3_stop_event_worker(g);
	return r;
}

static void dwc3_gadget_config_params(usb_gadget *gadget, struct usb_dcd_config_params *params)
{
	dwc3_gadget *g = dwc3_from_usb_gadget(gadget);
	uint8_t hird = 12;

	params->besl_baseline = USB_DEFAULT_BESL_UNSPECIFIED;
	params->besl_deep = USB_DEFAULT_BESL_UNSPECIFIED;
	if (!g->dis_enblslpm) {
		params->besl_baseline = 1;
		if (g->dev && dwc3_gadget_of_bool(g->dev, "snps,is-utmi-l1-suspend")) {
			if (of_read_u8(&g->dev->of, "snps,hird-threshold", &hird))
				hird = 12;
			params->besl_deep = MIN(MAX(hird, 2U), 15U);
		}
	}
	params->bU1devExitLat =
		g->dev && dwc3_gadget_of_bool(g->dev, "snps,dis-u1-entry-quirk") ? 0 : 1;
	params->bU2DevExitLat =
		g->dev && dwc3_gadget_of_bool(g->dev, "snps,dis-u2-entry-quirk") ? 0 : 500;
}

const usb_gadget_ops dwc3_gadget_ops={
	.get_config_params = dwc3_gadget_config_params,
	.get_frame=dwc3_gadget_get_frame_op,
	.wakeup=dwc3_gadget_wakeup_op,
	.set_selfpowered=dwc3_gadget_set_selfpowered_op,
	.vbus_session=dwc3_gadget_vbus_session_op,
	.vbus_draw=dwc3_gadget_vbus_draw_op,
	.pullup=dwc3_gadget_pullup_op,
	.udc_start=dwc3_gadget_udc_start_op,
	.udc_stop=dwc3_gadget_udc_stop_op,
};

uint32_t dwc3_event_enable_mask(const dwc3_gadget*g){
	uint32_t mask=DWC3_DEVTEN_DISCONNECT|DWC3_DEVTEN_RESET|
		DWC3_DEVTEN_CONNECT_DONE|DWC3_DEVTEN_WAKEUP|
		DWC3_DEVTEN_ERRATIC|DWC3_DEVTEN_COMMAND|DWC3_DEVTEN_OVERFLOW;
	if(!dwc3_classic(g)||g->revision<0x250aU)mask|=DWC3_DEVTEN_LINK_STATUS;
	if(!dwc3_classic(g)||g->revision>=0x230aU)mask|=DWC3_DEVTEN_SUSPEND;
	return mask;
}

static uint32_t dwc3_speed_to_dcfg(const dwc3_gadget*g,usb_speed speed){
	switch(speed){
	case USB_SPEED_FULL:
		return DWC3_DCFG_FULLSPEED;
	case USB_SPEED_HIGH:
		return DWC3_DCFG_HIGHSPEED;
	case USB_SPEED_SUPER:
		return DWC3_DCFG_SUPERSPEED;
	case USB_SPEED_SUPER_PLUS:
		if(dwc3_classic(g))
			return DWC3_DCFG_SUPERSPEED;
		return DWC3_DCFG_SUPERSPEED_PLUS;
	default:
		return DWC3_DCFG_HIGHSPEED;
	}
}

static usb_speed dwc3_dcfg_to_speed(uint32_t speed){
	switch(speed){
	case DWC3_DCFG_HIGHSPEED:
		return USB_SPEED_HIGH;
	case DWC3_DCFG_FULLSPEED:
		return USB_SPEED_FULL;
	case DWC3_DCFG_SUPERSPEED:
		return USB_SPEED_SUPER;
	case DWC3_DCFG_SUPERSPEED_PLUS:
		return USB_SPEED_SUPER_PLUS;
	default:
		return USB_SPEED_UNKNOWN;
	}
}

static uint32_t dwc3_restart_speed(const dwc3_gadget*g,uint32_t speed){
	usb_speed selected=dwc3_dcfg_to_speed(speed);
	usb_speed limit=g->gadget.controller_max_speed;
	if(limit<USB_SPEED_FULL)
		limit=g->gadget.max_speed;
	if(limit>g->hardware_max_speed)
		limit=g->hardware_max_speed;
	if(limit<USB_SPEED_FULL)
		limit=USB_SPEED_FULL;
	if(selected<USB_SPEED_FULL||selected>limit)
		selected=limit;
	return dwc3_speed_to_dcfg(g,selected);
}

static uint32_t dwc3_dcfg_speed(const dwc3_gadget*g){
	usb_speed speed=g->gadget.max_speed;
	if(g->ss_fallback)return DWC3_DCFG_HIGHSPEED;
	if(dwc3_classic(g)&&g->revision<0x220aU&&!g->dis_metastability&&g->hardware_max_speed>=USB_SPEED_SUPER)speed=USB_SPEED_SUPER;
	switch(speed){
		case USB_SPEED_FULL:return DWC3_DCFG_FULLSPEED;
		case USB_SPEED_HIGH:return DWC3_DCFG_HIGHSPEED;
		case USB_SPEED_SUPER:return DWC3_DCFG_SUPERSPEED;
		case USB_SPEED_SUPER_PLUS:
			if(dwc3_classic(g))return DWC3_DCFG_SUPERSPEED;
			return DWC3_DCFG_SUPERSPEED_PLUS;
		default:return DWC3_DCFG_HIGHSPEED;
	}
}

int dwc3_sync_speed_locked(dwc3_gadget *g, usb_speed speed)
{
	uint32_t dcfg, target;
	bool running;
	int r;

	target = dwc3_dcfg_speed(g);
	if (speed == USB_SPEED_HIGH)
		target = DWC3_DCFG_HIGHSPEED;
	else if (speed == USB_SPEED_FULL)
		target = DWC3_DCFG_FULLSPEED;
	dcfg = dwc3_readl(g, DWC3_DCFG);
	if ((dcfg & DWC3_DCFG_SPEED_MASK) == target)
		return 0;
	running = g->running;
	for (unsigned int i = 2; i < g->num_eps; i++) {
		r = dwc3_end_transfer_locked(&g->eps[i], true);
		if (r)
			return r;
	}
	r = dwc3_run_stop_locked(g, false);
	if (r)
		return r;
	dwc3_writel(g, DWC3_DCFG, (dcfg & ~DWC3_DCFG_SPEED_MASK) | target);
	return running ? dwc3_run_stop_locked(g, true) : 0;
}

int dwc3_rearm_superspeed_locked(dwc3_gadget *g)
{
	g->ss_fallback = false;
	g->ss_training_started = 0;
	if (!g->active || !g->running || g->stopping || g->activating ||
	    g->gadget.max_speed < USB_SPEED_SUPER)
		return 0;
	return dwc3_sync_speed_locked(g, USB_SPEED_UNKNOWN);
}

static void dwc3_write_dcfg_locked(dwc3_gadget*g,uint32_t speed){
	uint32_t dcfg=dwc3_readl(g,DWC3_DCFG);
	unsigned mdwidth=DWC3_GHWPARAMS0_MDWIDTH(g->hwparams0);
	unsigned depth=DWC3_GHWPARAMS7_RAM2_DEPTH(g->hwparams7),nump=0;
	if(((g->snpsid&DWC3_GSNPSID_MASK)>>16)==0x3332U)
		mdwidth+=DWC3_GHWPARAMS6_MDWIDTH(g->hwparams6);
	dcfg&=~(DWC3_DCFG_SPEED_MASK|DWC3_DCFG_DEVADDR_MASK|
		DWC3_DCFG_NUMP_MASK|DWC3_DCFG_LPM_CAP);
	dcfg|=speed|DWC3_DCFG_IGNSTRMPP;
	if(mdwidth&&depth&&((uint64_t)depth*mdwidth/8U)>40U)
		nump=(unsigned)((((uint64_t)depth*mdwidth/8U)-40U)/1024U);
	dcfg|=DWC3_DCFG_NUMP(MIN(nump,16U));
	if(!g->usb2_lpm_disabled)dcfg|=DWC3_DCFG_LPM_CAP;
	dwc3_writel(g,DWC3_DCFG,dcfg);
	if(g->mst_capable&&dwc3_offset_valid(g,DWC3_DCFG1))
		dwc3_writel(g,DWC3_DCFG1,dwc3_readl(g,DWC3_DCFG1)&~DWC3_DCFG1_DIS_MST_ENH);
}

void dwc3_program_dcfg_locked(dwc3_gadget*g){
	dwc3_write_dcfg_locked(g,dwc3_dcfg_speed(g));
}

void dwc3_program_lpm_locked(dwc3_gadget *g)
{
	uint32_t dcfg = dwc3_readl(g, DWC3_DCFG);
	uint32_t dctl = dwc3_readl(g, DWC3_DCTL);
	uint8_t hird = 12, nyet = 15;
	bool capable = !g->usb2_lpm_disabled && g->gadget.speed <= USB_SPEED_HIGH &&
		       (!dwc3_classic(g) || g->revision > 0x194aU);

	dcfg &= ~DWC3_DCFG_LPM_CAP;
	dctl &= ~(DWC3_DCTL_HIRD_THRES_MASK | DWC3_DCTL_L1_HIBER_EN);
	if (capable) {
		dcfg |= DWC3_DCFG_LPM_CAP;
		if (g->dev) {
			if (of_read_u8(&g->dev->of, "snps,hird-threshold", &hird))
				hird = 12;
			if (of_read_u8(&g->dev->of, "snps,lpm-nyet-threshold", &nyet))
				nyet = 15;
			if (dwc3_gadget_of_bool(g->dev, "snps,is-utmi-l1-suspend"))
				hird |= BIT(4);
		}
		dctl |= DWC3_DCTL_HIRD_THRES(hird);
		if (g->dev && dwc3_gadget_of_bool(g->dev, "snps,has-lpm-erratum") &&
		    (!dwc3_classic(g) || g->revision >= 0x240aU)) {
			dctl &= ~DWC3_DCTL_NYET_THRES_MASK;
			dctl |= DWC3_DCTL_NYET_THRES(nyet);
		}
	}
	dwc3_writel(g, DWC3_DCFG, dcfg);
	dwc3_writel(g, DWC3_DCTL, dctl);
}

static unsigned dwc3_fifo_depth(const dwc3_gadget*g,uint32_t value){
	return dwc3_classic(g)?DWC3_GTXFIFOSIZ_TXFDEP(value):
		(value&0x7fffU);
}

static void dwc3_clear_tx_fifo_range_locked(dwc3_gadget*g,unsigned start_physical){
	for(unsigned physical=start_physical;physical<g->num_eps;physical+=2U){
		uint32_t off=DWC3_GTXFIFOSIZ(physical>>1);
		if(!dwc3_offset_valid(g,off))continue;
		/* DWC_usb31+ keeps TXFRAMNUM in bit 15; only clear depth and start address. */
		uint32_t cleared=dwc3_classic(g)?0U:(dwc3_readl(g,off)&(uint32_t)BIT(15));
		dwc3_writel(g,off,cleared);
		g->eps[physical].fifo_resized=false;
	}
}

void dwc3_clear_tx_fifos_locked(dwc3_gadget*g){
	if(!g->tx_fifo_resize)return;
	g->last_fifo_depth=dwc3_fifo_depth(g,dwc3_readl(g,DWC3_GTXFIFOSIZ(0)));
	g->fifo_resized=0;
	dwc3_clear_tx_fifo_range_locked(g,3U);
}

static bool dwc3_tx_fifo_geometry(const dwc3_gadget*g,unsigned*mdwidth_out,unsigned*start_out,unsigned*ram_depth_out){
	unsigned mdwidth=DWC3_GHWPARAMS0_MDWIDTH(g->hwparams0);
	if(((g->snpsid&DWC3_GSNPSID_MASK)>>16)==0x3332U)
		mdwidth+=DWC3_GHWPARAMS6_MDWIDTH(g->hwparams6);
	mdwidth>>=3;
	if(!mdwidth)return false;
	unsigned ram_depth=DWC3_GHWPARAMS1_SPRAM(g->hwparams1)?
		DWC3_GHWPARAMS6_RAM0_DEPTH(g->hwparams6):
		DWC3_GHWPARAMS7_RAM1_DEPTH(g->hwparams7);
	unsigned start=DWC3_GTXFIFOSIZ_TXFSTADDR(dwc3_readl(g,DWC3_GTXFIFOSIZ(0)));
	if(DWC3_GHWPARAMS1_SPRAM(g->hwparams1)){
		unsigned start_words=start>>16;
		ram_depth=ram_depth>start_words?ram_depth-start_words:0U;
	}
	*mdwidth_out=mdwidth;
	*start_out=start;
	*ram_depth_out=ram_depth;
	return true;
}

static unsigned dwc3_tx_fifo_size(const dwc3_gadget*g,unsigned mdwidth,unsigned mult){
	if(dwc3_classic(g)&&g->revision<0x290aU)return mult*(1024U/mdwidth)+1U;
	return mult*((1024U+mdwidth)/mdwidth+1U)+1U;
}

int dwc3_resize_tx_fifo_locked(dwc3_ep*ep,const usb_endpoint_descriptor*desc){
	dwc3_gadget*g=ep->gadget;
	unsigned mdwidth,fifo,start,ram_depth,min_depth,remaining,fifo_size,depth;
	unsigned num_fifos=1,num_in_ep,type;
	uint32_t value;
	if(!g->tx_fifo_resize||!ep->direction_in||ep->physical<=1U||ep->fifo_resized)return 0;
	type=desc->bmAttributes&USB_ENDPOINT_XFERTYPE_MASK;
	if(type!=USB_ENDPOINT_XFER_BULK&&type!=USB_ENDPOINT_XFER_ISOC)return 0;
	if(!dwc3_tx_fifo_geometry(g,&mdwidth,&start,&ram_depth))return 0;
	if(g->gadget.speed>=USB_SPEED_SUPER&&(type==USB_ENDPOINT_XFER_BULK||type==USB_ENDPOINT_XFER_ISOC))
		num_fifos=MIN((unsigned)ep->desired_burst,6U);
	else if(g->gadget.speed>=USB_SPEED_HIGH&&type==USB_ENDPOINT_XFER_ISOC)
		num_fifos=MIN(ep->desired_mult,6U);
	else if(type==USB_ENDPOINT_XFER_BULK)num_fifos=2;
	if(!num_fifos)num_fifos=1;
	fifo=dwc3_tx_fifo_size(g,mdwidth,1);
	num_in_ep=g->num_in_eps>g->fifo_resized?g->num_in_eps-g->fifo_resized:1U;
	min_depth=num_in_ep*(fifo+1U);
	remaining=ram_depth>min_depth+g->last_fifo_depth?
		ram_depth-min_depth-g->last_fifo_depth:0;
	fifo_size=(num_fifos-1U)*fifo;
	if(remaining<fifo_size)fifo_size=remaining;
	fifo_size+=fifo+1U;
	value=fifo_size|(start+(g->last_fifo_depth<<16));
	depth=dwc3_fifo_depth(g,value);
	if(!depth||g->last_fifo_depth+depth>=ram_depth)RET(ENOSPC);
	dwc3_writel(g,DWC3_GTXFIFOSIZ(ep->physical>>1),value);
	g->last_fifo_depth+=depth;
	g->fifo_resized++;
	ep->fifo_resized=true;
	return 0;
}

bool dwc3_setup_watch_claim(dwc3_gadget*g,uint64_t now,uint64_t*elapsed,unsigned*attempt){
	uintn_t flags=spinlock_lock_irqsave(&g->lock);
	bool due=g->connected&&!g->suspended&&!g->setup_seen&&!g->setup_watch_closed&&
		g->setup_reconnects<DWC3_SETUP_RECONNECTS&&
		g->pullup_wanted&&g->active&&!g->stopping&&!g->destroying&&
		now>=g->setup_watch_since&&now-g->setup_watch_since>=g->setup_watch_ms;
	if(due){
		*elapsed=now-g->setup_watch_since;
		*attempt=++g->setup_reconnects;
		g->setup_watch_claim_gen=g->setup_watch_gen;
	}
	spinlock_unlock_irqrestore(&g->lock,flags);
	return due;
}

void(*dwc3_setup_watch_claimed_hook)(dwc3_gadget*g);
void(*dwc3_setup_watch_stopped_hook)(dwc3_gadget*g);

/*
 * Under the gadget core's lock, just before the pull-down: give up if a
 * SETUP, reset, disconnect, suspend or stop came after the claim, and have
 * the pull-down itself check again under g->lock, where events land.
 */
static int dwc3_setup_watch_prepare(usb_gadget*gadget,void*context){
	dwc3_gadget*g=context;
	uintn_t flags=spinlock_lock_irqsave(&g->lock);
	bool current=g->setup_watch_gen==g->setup_watch_claim_gen;
	g->setup_watch_expect=current;
	spinlock_unlock_irqrestore(&g->lock,flags);
	(void)gadget;
	return current?0:ECANCELED;
}

/*
 * The pull-up goes off and on again under the gadget core's lock, so an
 * unbind, a bind or another pull-up change waits for it or finds it done.
 */
void dwc3_setup_watch_fire(dwc3_gadget*g,uint64_t now){
	uint64_t elapsed;
	unsigned attempt;
	int r;
	if(!dwc3_setup_watch_claim(g,now,&elapsed,&attempt))return;
	if(dwc3_setup_watch_claimed_hook)dwc3_setup_watch_claimed_hook(g);
	dev_info(g->dev,"no SETUP %llu ms after connect done: soft reconnect %u of %u",
		(unsigned long long)elapsed,attempt,DWC3_SETUP_RECONNECTS);
	r=usb_gadget_soft_reconnect(&g->gadget,DWC3_SOFT_DISCONNECT_MS,dwc3_setup_watch_prepare,g);
	if(r==ECANCELED)dev_info(g->dev,"soft reconnect %u cancelled: the bus changed meanwhile",attempt);
	else if(r)dev_warn(g->dev,"soft reconnect failed: %s",strerror(r));
}

static void dwc3_setup_watch_expire(work_struct*work){
	dwc3_gadget*g=container_of(to_delayed_work(work),dwc3_gadget,setup_watch);
	dwc3_setup_watch_fire(g,timer_read_milliseconds());
}

void dwc3_setup_watch_init(dwc3_gadget*g){
	INIT_DELAYED_WORK(&g->setup_watch,dwc3_setup_watch_expire);
	g->setup_watch_ms=DWC3_SETUP_WATCH_MS;
	g->setup_watch_ready=true;
}

void dwc3_setup_watch_arm_locked(dwc3_gadget*g){
	if(!g->setup_watch_ready||g->setup_watch_closed||!g->active||g->stopping||g->destroying||
		g->setup_seen||g->setup_reconnects>=DWC3_SETUP_RECONNECTS)return;
	g->setup_watch_gen++;
	g->setup_watch_since=timer_read_milliseconds();
	(void)mod_delayed_work(system_wq,&g->setup_watch,g->setup_watch_ms);
}

/*
 * A bus reset keeps the tries: a hub that trains the link without telling
 * its host resets and connects again on its own, so the count would never
 * run out. A disconnect or a SETUP starts a new connection's tries.
 */
void dwc3_setup_watch_reset_locked(dwc3_gadget*g){
	g->setup_seen=false;
	g->setup_watch_gen++;
	dwc3_setup_watch_arm_locked(g);
}

void dwc3_setup_watch_drop_locked(dwc3_gadget*g){
	g->setup_seen=false;
	g->setup_reconnects=0;
	g->setup_watch_gen++;
	if(g->setup_watch_ready)(void)cancel_delayed_work(&g->setup_watch);
}

void dwc3_setup_watch_quiet_locked(dwc3_gadget*g){
	g->setup_watch_gen++;
	if(g->setup_watch_ready)(void)cancel_delayed_work(&g->setup_watch);
}

void dwc3_setup_watch_seen_locked(dwc3_gadget*g){
	/* a host that enumerated once earns fresh tries for a later connection */
	g->setup_reconnects=0;
	g->setup_watch_gen++;
	if(g->setup_seen)return;
	g->setup_seen=true;
	if(g->setup_watch_ready)(void)cancel_delayed_work(&g->setup_watch);
}

void dwc3_setup_watch_open_locked(dwc3_gadget*g){
	g->setup_watch_closed=false;
	g->setup_seen=false;
	g->setup_reconnects=0;
}

void dwc3_setup_watch_resume_locked(dwc3_gadget*g){
	g->setup_watch_closed=false;
	if(g->connected&&!g->setup_seen)dwc3_setup_watch_arm_locked(g);
}

void dwc3_setup_watch_stop(dwc3_gadget*g){
	uintn_t flags=spinlock_lock_irqsave(&g->lock);
	g->setup_watch_closed=true;
	g->setup_watch_gen++;
	spinlock_unlock_irqrestore(&g->lock,flags);
	if(g->setup_watch_ready)(void)cancel_delayed_work_sync(&g->setup_watch);
	if(dwc3_setup_watch_stopped_hook)dwc3_setup_watch_stopped_hook(g);
}

void dwc3_state_trace(dwc3_gadget*g,const char*why){
	char line[288];
	uint32_t dctl,dsts,phy,gtx0,gtx1;
	unsigned e1,e2,cmd1,cmd2;
	int length;
	if(!g)return;
	dctl=dwc3_readl(g,DWC3_DCTL);
	dsts=dwc3_readl(g,DWC3_DSTS);
	phy=dwc3_readl(g,DWC3_GUSB2PHYCFG(0));
	gtx0=dwc3_readl(g,DWC3_GTXFIFOSIZ(0));
	gtx1=dwc3_readl(g,DWC3_GTXFIFOSIZ(1));
	cmd1=g->num_eps>2U?dwc3_readl(g,DWC3_DEPCMD(2)):0;
	cmd2=g->num_eps>3U?dwc3_readl(g,DWC3_DEPCMD(3)):0;
	e1=g->eps[2].configured?1U:0U;
	e1=(e1<<1)|(g->eps[2].hw_enabled?1U:0U);
	e1=(e1<<1)|(g->eps[2].transfer_started?1U:0U);
	e2=g->eps[3].configured?1U:0U;
	e2=(e2<<1)|(g->eps[3].hw_enabled?1U:0U);
	e2=(e2<<1)|(g->eps[3].transfer_started?1U:0U);
	length=snprintf(line,sizeof(line),
		"usb-state %s run=%u conn=%u sus=%u spd=%u dctl=%08x dsts=%08x phy=%08x "
		"e2=%u/r%u e3=%u/r%u d2=%08x d3=%08x gtx=%08x,%08x",
		why,g->running?1U:0U,g->connected?1U:0U,g->suspended?1U:0U,
		(unsigned)g->gadget.speed,dctl,dsts,phy,e1,
		g->eps[2].resource_index,cmd1,e2,g->eps[3].resource_index,cmd2,gtx0,gtx1);
	if(length<=0)return;
	dev_debug(g->dev, "%s", line);
	if(length<(int)sizeof(line)-1){
		line[length++]='\n';
		line[length]=0;
	}
	(void)ramoops_write_atomic(line,MIN((size_t)length,sizeof(line)-1U));
}

void dwc3_gadget_prepare_debug_fifos(dwc3_gadget*g){
	if(!g||!g->base)return;
	uintn_t flags=spinlock_lock_irqsave(&g->lock);
	if(!g->tx_fifo_resize){
		spinlock_unlock_irqrestore(&g->lock,flags);
		return;
	}
	if(g->num_eps<=3U||!dwc3_offset_valid(g,DWC3_GTXFIFOSIZ(1))){
		spinlock_unlock_irqrestore(&g->lock,flags);
		return;
	}
	uint32_t gtx0=dwc3_readl(g,DWC3_GTXFIFOSIZ(0));
	unsigned depth0=dwc3_fifo_depth(g,gtx0);
	unsigned mdwidth=0,start0=0,ram_depth=0;
	bool geom_ok=dwc3_tx_fifo_geometry(g,&mdwidth,&start0,&ram_depth);
	if(!geom_ok||!depth0||ram_depth<=depth0+1U){
		spinlock_unlock_irqrestore(&g->lock,flags);
		log_warn("KDNET DWC3 TX FIFOs skipped: ram=%u mdw=%u gtx0=%#x",ram_depth,mdwidth,gtx0);
		return;
	}
	/* KDNET ResetController only sets DCTL.CSFTRST and leaves GTXFIFOSIZ untouched, while
	 * ConfigureEndpoint maps EP1 IN (0x81, physical EP 3) to TX FIFO 1. Clear higher TX FIFOs
	 * so nothing overlaps and program a valid GTXFIFOSIZ(1) right after TX FIFO 0. */
	dwc3_clear_tx_fifo_range_locked(g,5U);
	unsigned max_depth=dwc3_classic(g)?0xffffU:0x7fffU;
	unsigned avail=MIN(ram_depth-depth0-1U,max_depth);
	unsigned want=dwc3_tx_fifo_size(g,mdwidth,2U);
	unsigned depth1=MIN(want,avail);
	uint32_t keep=dwc3_classic(g)?0U:(dwc3_readl(g,DWC3_GTXFIFOSIZ(1))&(uint32_t)BIT(15));
	uint32_t val1=(depth1&max_depth)|keep|(start0+(depth0<<16));
	dwc3_writel(g,DWC3_GTXFIFOSIZ(1),val1);
	g->last_fifo_depth=depth0+depth1;
	g->fifo_resized=0;
	g->eps[3].fifo_resized=false;
	spinlock_unlock_irqrestore(&g->lock,flags);
}


int dwc3_configure_endpoints_locked(dwc3_gadget*g){
	usb_endpoint_descriptor descriptor={
		.bLength=sizeof(descriptor),
		.bDescriptorType=USB_DT_ENDPOINT,
		.bmAttributes=USB_ENDPOINT_XFER_CONTROL,
		.wMaxPacketSize=usb_cpu_to_le16(512),
	};
	int r;
	if((r=dwc3_start_configuration_locked(g,0))!=0)return r;
	descriptor.bEndpointAddress=0;
	if((r=dwc3_hw_enable_ep_locked(&g->eps[0],&descriptor,NULL,DWC3_DEPCFG_ACTION_INIT))!=0)return r;
	descriptor.bEndpointAddress=USB_DIR_IN;
	if((r=dwc3_hw_enable_ep_locked(&g->eps[1],&descriptor,NULL,DWC3_DEPCFG_ACTION_INIT))!=0)return r;
	g->eps[0].ep.maxpacket=g->eps[1].ep.maxpacket=512U;
	for(unsigned i=2;i<g->num_eps;i++){
		dwc3_ep*ep=&g->eps[i];
		if(!ep->ep.ops||!ep->configured||!ep->ep.desc)continue;
		if((r=dwc3_hw_enable_ep_locked(ep,ep->ep.desc,ep->ep.comp_desc,DWC3_DEPCFG_ACTION_INIT))!=0)return r;
	}
	return 0;
}

static bool dwc3_endpoint_reserved(dwc3_gadget*g,unsigned physical){
	fdt tree=of_node_get_fdt(&g->dev->of);
	const uint8_t*property;
	int length;
	if(physical<2U||!tree)return false;
	property=fdt_getprop(tree,g->dev->of.node,"snps,reserved-endpoints",&length);
	if(!property||length<=0)return false;
	for(int i=0;i<length;i++)if(property[i]==physical)return true;
	return false;
}

usb_speed dwc3_parse_maximum_speed(dwc3_gadget *g)
{
	char *value = of_read_string(&g->dev->of, "maximum-speed", NULL);
	usb_speed speed = g->hardware_max_speed;

	if (value) {
		if (!strcmp(value, "low-speed"))
			speed = USB_SPEED_LOW;
		else if (!strcmp(value, "full-speed"))
			speed = USB_SPEED_FULL;
		else if (!strcmp(value, "high-speed"))
			speed = USB_SPEED_HIGH;
		else if (!strcmp(value, "super-speed"))
			speed = USB_SPEED_SUPER;
		else if (!strcmp(value, "super-speed-plus") ||
			 !strcmp(value, "super-speed-plus-gen2x1") ||
			 !strcmp(value, "super-speed-plus-gen1x2") ||
			 !strcmp(value, "super-speed-plus-gen2x2"))
			speed = USB_SPEED_SUPER_PLUS;
		else
			dev_warn(g->dev, "ignoring unknown maximum-speed '%s'", value);
		free(value);
	}
	if (speed > g->hardware_max_speed)
		speed = g->hardware_max_speed;
	return speed;
}

usb_speed dwc3_maximum_speed(dwc3_gadget *g)
{
	usb_speed speed = dwc3_parse_maximum_speed(g);

	return MAX(speed, USB_SPEED_FULL);
}

static int dwc3_initialize_endpoints(dwc3_gadget*g){
	usb_ep*tail=NULL;
	for(unsigned physical=0;physical<g->num_eps;physical++){
		dwc3_ep*ep=&g->eps[physical];
		unsigned number=physical>>1;
		bool reserved=dwc3_endpoint_reserved(g,physical);
		ep->gadget=g;
		ep->physical=(uint8_t)physical;
		ep->direction_in=(physical&1U)!=0;
		snprintf(
			ep->name,sizeof(ep->name),"ep%u%s",number,
			ep->direction_in?"in":"out"
		);
		ep->ep.name=ep->name;
		ep->ep.gadget=&g->gadget;
		ep->ep.address=(uint8_t)(number|(ep->direction_in?USB_DIR_IN:0));
		ep->ep.maxpacket_limit=physical<2U?512U:1024U;
		ep->ep.max_streams=physical<2U?0U:16U;
		if(physical<2U){
			ep->ep.ops=&dwc3_ep0_ops;
			ep->ep.caps.type_control=true;
			ep->ep.caps.dir_in=ep->ep.caps.dir_out=true;
			ep->desired_packet=512U;
			ep->desired_mult=1U;
			continue;
		}
		if(reserved)continue;
		ep->ep.ops=&dwc3_ep_ops;
		ep->ep.caps.type_iso=ep->ep.caps.type_bulk=
			ep->ep.caps.type_int=true;
		ep->ep.caps.dir_in=ep->direction_in;
		ep->ep.caps.dir_out=!ep->direction_in;
		ep->trbs=g->endpoint_trb_pool+(physical-2U)*DWC3_TRB_COUNT;
		ep->trbs_dma=g->endpoint_trb_pool_dma+(dma_addr_t)(physical-2U)*sizeof(*ep->trbs)*DWC3_TRB_COUNT;
		dwc3_init_trb_ring(ep);
		if(tail)tail->next=&ep->ep;else g->gadget.endpoints=&ep->ep;
		tail=&ep->ep;
	}
	g->gadget.ep0=&g->eps[0].ep;
	return 0;
}

void dwc3_free_resources(dwc3_gadget*g){
	if(!g)return;
	if(g->endpoint_trb_pool){
		dma_free_coherent(
			g->dma_dev,g->endpoint_trb_pool_size,g->endpoint_trb_pool,
			g->endpoint_trb_pool_dma
		);
		g->endpoint_trb_pool=NULL;
	}
	if(g->bounce){
		dma_free_coherent(g->dma_dev,DWC3_BOUNCE_SIZE,g->bounce,g->bounce_dma);
		g->bounce=NULL;
	}
	if(g->setup_buffer){
		dma_free_coherent(g->dma_dev,DWC3_SETUP_BUFFER_SIZE,g->setup_buffer,g->setup_dma);
		g->setup_buffer=NULL;
	}
	if(g->ep0_trbs){
		dma_free_coherent(g->dma_dev,sizeof(*g->ep0_trbs)*2U,g->ep0_trbs,g->ep0_trbs_dma);
		g->ep0_trbs=NULL;
	}
	if(g->control){
		dma_free_coherent(g->dma_dev,PAGE_SIZE,g->control,g->control_dma);
		g->control=NULL;
	}
	if(g->event_buffer){
		dma_free_coherent(g->dma_dev,DWC3_EVENT_BUFFER_SIZE,g->event_buffer,g->event_dma);
		g->event_buffer=NULL;
	}
	if(g->event_cache){
		free(g->event_cache);
		g->event_cache=NULL;
	}
}

int dwc3_gadget_create(device*dev,void*base,size_t length,dwc3_gadget**out){
	dwc3_gadget*g;
	uint32_t mode;
	int r;
	if(unlikely(!out))return EINVAL;
	*out=NULL;
	if(unlikely(!dev||!base||length<DWC3_DEP_BASE(2)))return EINVAL;
	if(unlikely(!(g=zalloc(sizeof(*g)))))return ENOMEM;
	g->dev=dev;
	g->dma_dev=dev;
	if(dwc3_gadget_of_bool(dev,"linux,sysdev_is_parent")){
		if(unlikely(!dev->parent)){
			r=ENODEV;
			goto fail;
		}
		g->dma_dev=dev->parent;
	}
	g->base=base;
	g->length=length;
	spinlock_init(&g->lock);
	spinlock_init(&g->event_lock);
	dwc3_setup_watch_init(g);
	completion_init(&g->event_ready,"dwc3-event");
	dev_verbose(dev,"DWC3 gadget: controller state allocated");
	if(!dwc3_offset_valid(g,DWC3_GHWPARAMS9)&&!dwc3_offset_valid(g,DWC3_DEP_BASE(1))){
		r=ERANGE;
		goto fail;
	}
	g->snpsid=dwc3_readl(g,DWC3_GSNPSID);
	dev_verbose(dev,"DWC3 gadget: GSNPSID read 0x%x",g->snpsid);
	if(!dwc3_valid_id(g->snpsid)){
		r=ENODEV;
		goto fail;
	}
	g->revision=g->snpsid&0xffffU;
	g->hwparams0=dwc3_readl(g,DWC3_GHWPARAMS0);
	g->hwparams1=dwc3_readl(g,DWC3_GHWPARAMS1);
	g->hwparams3=dwc3_readl(g,DWC3_GHWPARAMS3);
	g->hwparams6=dwc3_readl(g,DWC3_GHWPARAMS6);
	g->hwparams7=dwc3_readl(g,DWC3_GHWPARAMS7);
	dev_verbose(dev,"DWC3 gadget: hardware parameters read");
	mode=g->hwparams0&DWC3_GHWPARAMS0_MODE_MASK;
	if(mode!=DWC3_GHWPARAMS0_MODE_GADGET&&mode!=DWC3_GHWPARAMS0_MODE_DRD){
		r=ENOTSUP;
		goto fail;
	}
	g->num_eps=DWC3_GHWPARAMS3_NUM_EPS(g->hwparams3);
	g->num_in_eps=DWC3_GHWPARAMS3_NUM_IN_EPS(g->hwparams3);
	if(g->num_eps<2U||g->num_eps>DWC3_MAX_ENDPOINTS||!g->num_in_eps||g->num_in_eps>g->num_eps){
		r=EPROTO;
		goto fail;
	}
	if(!dwc3_offset_valid(g,DWC3_DEPCMD(g->num_eps-1U))){
		r=ERANGE;
		goto fail;
	}
	dev_verbose(dev,"DWC3 gadget: %u endpoints detected",g->num_eps);
	g->address_width=DWC3_GHWPARAMS0_AWIDTH(g->hwparams0);
	if(g->address_width<32U)g->address_width=32U;
	if(g->address_width>64U)g->address_width=64U;
	g->hardware_max_speed=DWC3_GHWPARAMS3_SSPHY(g->hwparams3)?
		(dwc3_classic(g)?USB_SPEED_SUPER:USB_SPEED_SUPER_PLUS):USB_SPEED_HIGH;
	g->dis_u1_entry=dwc3_gadget_of_bool(dev,"snps,dis-u1-entry-quirk")||
		dwc3_gadget_of_bool(dev,"snps,dis_u1_entry_quirk");
	g->dis_u2_entry=dwc3_gadget_of_bool(dev,"snps,dis-u2-entry-quirk")||
		dwc3_gadget_of_bool(dev,"snps,dis_u2_entry_quirk");
	g->usb2_lpm_disabled=dwc3_gadget_of_bool(dev,"snps,usb2-gadget-lpm-disable")||
		dwc3_gadget_usb2_lpm_quirk(dev);
	g->dis_metastability=dwc3_gadget_of_bool(dev,"snps,dis-metastability-quirk")||
		dwc3_gadget_of_bool(dev,"snps,dis_metastability_quirk");
	/*
	 * Qualcomm DWC3 glue keeps the USB 2.0 PHY awake: an L1 that puts the
	 * PHY to sleep is never exited and the next transfer fails. Mainline
	 * Qualcomm device trees carry both quirks; vendor ones may not.
	 */
	g->dis_enblslpm=dwc3_gadget_of_bool(dev,"snps,dis_enblslpm_quirk")||dwc3_gadget_qcom_glue(dev);
	g->dis_u2_susphy=dwc3_gadget_of_bool(dev,"snps,dis_u2_susphy_quirk")||dwc3_gadget_qcom_glue(dev);
	g->tx_fifo_resize=dwc3_gadget_of_bool(dev,"tx-fifo-resize");
	g->mst_capable=((g->snpsid&DWC3_GSNPSID_MASK)>>16)==0x3332U&&
		dwc3_offset_valid(g,DWC3_GHWPARAMS9)&&
		(dwc3_readl(g,DWC3_GHWPARAMS9)&DWC3_GHWPARAMS9_DEV_MST);
	dev_verbose(dev,"DWC3 gadget: DMA device %s",g->dma_dev->id);
	g->event_buffer=dma_alloc_coherent(g->dma_dev,DWC3_EVENT_BUFFER_SIZE,&g->event_dma);
	if(!g->event_buffer){
		r=ENOMEM;
		goto fail;
	}
	g->event_cache=zalloc(DWC3_EVENT_BUFFER_SIZE);
	if(!g->event_cache){
		r=ENOMEM;
		goto fail;
	}
	memzero(g->event_buffer,DWC3_EVENT_BUFFER_SIZE);
	g->ep0_trbs=dma_alloc_coherent(g->dma_dev,sizeof(*g->ep0_trbs)*2U,&g->ep0_trbs_dma);
	if(!g->ep0_trbs){
		r=ENOMEM;
		goto fail;
	}
	g->control=dma_alloc_coherent(g->dma_dev,PAGE_SIZE,&g->control_dma);
	if(!g->control){
		r=ENOMEM;
		goto fail;
	}
	g->setup_buffer=dma_alloc_coherent(g->dma_dev,DWC3_SETUP_BUFFER_SIZE,&g->setup_dma);
	if(!g->setup_buffer){
		r=ENOMEM;
		goto fail;
	}
	dev_debug(dev,
		"DWC3 EP0 DMA: coherent %u TRB %#llx SETUP %#llx data %#llx",
		dma_is_coherent(g->dma_dev),(unsigned long long)g->ep0_trbs_dma,
		(unsigned long long)g->control_dma,(unsigned long long)g->setup_dma);
	g->bounce=dma_alloc_coherent(g->dma_dev,DWC3_BOUNCE_SIZE,&g->bounce_dma);
	if(!g->bounce){
		r=ENOMEM;
		goto fail;
	}
	g->endpoint_trb_pool_size=(size_t)(g->num_eps-2U)*sizeof(*g->endpoint_trb_pool)*DWC3_TRB_COUNT;
	g->endpoint_trb_pool=dma_alloc_coherent(
		g->dma_dev,g->endpoint_trb_pool_size,&g->endpoint_trb_pool_dma
	);
	if(!g->endpoint_trb_pool){
		r=ENOMEM;
		goto fail;
	}
	dev_verbose(dev,"DWC3 gadget: DMA resources allocated");
	if(
		!dwc3_dma_fits(g,g->event_dma,DWC3_EVENT_BUFFER_SIZE)||
		!dwc3_dma_fits(g,g->ep0_trbs_dma,sizeof(*g->ep0_trbs)*2U)||
		!dwc3_dma_fits(g,g->setup_dma,DWC3_SETUP_BUFFER_SIZE)||
		!dwc3_dma_fits(g,g->bounce_dma,DWC3_BOUNCE_SIZE)||
		!dwc3_dma_fits(g,g->endpoint_trb_pool_dma,g->endpoint_trb_pool_size)
	){
		r=EOVERFLOW;
		goto fail;
	}
	if(
		((uintptr_t)g->endpoint_trb_pool&(DWC3_TRB_ALIGNMENT-1U))||
		(g->endpoint_trb_pool_dma&(DWC3_TRB_ALIGNMENT-1U))
	){
		r=EFAULT;
		goto fail;
	}
	if((r=dwc3_gadget_handoff_register(g))!=0)goto fail;
	g->gadget.ops=&dwc3_gadget_ops;
	g->gadget.controller_data=g;
	g->gadget.max_speed = dwc3_maximum_speed(g);
	g->gadget.lpm_capable=!g->usb2_lpm_disabled;
	snprintf(g->name,sizeof(g->name),"%s-gadget",dev->id[0]?dev->id:"dwc3");
	g->gadget.name=g->name;
	if((r=dwc3_initialize_endpoints(g))!=0)goto fail;
	if((r=usb_add_gadget_udc(dev,&g->gadget))!=0)goto fail;
	dwc3_counters_publish(g);
	dev_info(
		dev,
		"DWC3 UDC %x.%04x: %u physical endpoints, %u IN, %u-bit DMA",
		(g->snpsid&DWC3_GSNPSID_MASK)>>16,
		g->revision,
		g->num_eps,
		g->num_in_eps,
		g->address_width
	);
	*out=g;
	return 0;
fail:
	/* A participant that cannot be dropped still covers these buffers. */
	if(dwc3_gadget_handoff_unregister(g)==0){
		dwc3_free_resources(g);
		free(g);
	}
	return r;
}
