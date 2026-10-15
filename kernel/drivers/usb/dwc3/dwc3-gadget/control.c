#define TAG "dwc3-gadget"
#include"gadget-controller.h"

int dwc3_ep0_handle_special_locked(dwc3_gadget*g,const usb_ctrlrequest*control,dwc3_setup_result*result){
	uint16_t value=usb_get_le16(&control->wValue);
	uint16_t index=usb_get_le16(&control->wIndex);
	uint16_t length=usb_get_le16(&control->wLength);
	uint8_t type=control->bRequestType;
	uint32_t dctl, dcfg;
	usb_device_state state;
	bool set;
	spinlock_lock(&g->gadget.state_lock);
	state=g->gadget.state==USB_STATE_SUSPENDED?
		g->gadget.state_before_suspend:g->gadget.state;
	spinlock_unlock(&g->gadget.state_lock);
	result->dispatch=true;
	if((type&USB_TYPE_MASK)!=USB_TYPE_STANDARD)return 0;
	switch(control->bRequest){
		case USB_REQ_SET_ADDRESS:
			if(type!=(USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE)||index||length||value>USB_MAX_ADDRESS||state==USB_STATE_CONFIGURED)RET(EINVAL);
			/* DWC3 needs the new address before the status handshake. */
			dcfg = dwc3_readl(g, DWC3_DCFG) & ~DWC3_DCFG_DEVADDR_MASK;
			dwc3_writel(g, DWC3_DCFG, dcfg | DWC3_DCFG_DEVADDR(value));
			usb_gadget_set_state(&g->gadget,
					     value ? USB_STATE_ADDRESS : USB_STATE_DEFAULT);
			result->dispatch=false;
			result->internal=true;
			return 0;
		case USB_REQ_CLEAR_FEATURE:
		case USB_REQ_SET_FEATURE:
			set=control->bRequest==USB_REQ_SET_FEATURE;
			if((type&USB_RECIP_MASK)!=USB_RECIP_DEVICE)return 0;
			if((type&USB_DIR_IN)||length)RET(EINVAL);
			if(value==USB_DEVICE_U1_ENABLE||value==USB_DEVICE_U2_ENABLE){
				if(
					index||state!=USB_STATE_CONFIGURED||g->gadget.speed<USB_SPEED_SUPER||
					(set&&((value==USB_DEVICE_U1_ENABLE&&g->dis_u1_entry)||(value==USB_DEVICE_U2_ENABLE&&g->dis_u2_entry)))
				)RET(EINVAL);
				dctl=dwc3_readl(g,DWC3_DCTL);
				if(value==USB_DEVICE_U1_ENABLE){
					if(set)dctl|=DWC3_DCTL_INITU1ENA;
					else dctl&=~DWC3_DCTL_INITU1ENA;
				}else{
					if(set)dctl|=DWC3_DCTL_INITU2ENA;
					else dctl&=~DWC3_DCTL_INITU2ENA;
				}
				dwc3_writel(g,DWC3_DCTL,dctl);
				spinlock_lock(&g->gadget.state_lock);
				if(value==USB_DEVICE_U1_ENABLE)g->gadget.u1_enabled=set;
				else g->gadget.u2_enabled=set;
				spinlock_unlock(&g->gadget.state_lock);
				result->dispatch=false;
				result->internal=true;
				return 0;
			}
			if(value==USB_DEVICE_LTM_ENABLE)RET(EINVAL);
			if(value==USB_DEVICE_TEST_MODE){
				uint8_t mode=(uint8_t)(index>>8);
				if(!set||(index&0xffU)||mode<USB_TEST_J||mode>USB_TEST_FORCE_ENABLE||g->gadget.speed!=USB_SPEED_HIGH)RET(EINVAL);
				g->pending_test_mode=mode;
				g->pending_test_mode_valid=true;
				result->dispatch=false;
				result->internal=true;
				return 0;
			}
			return 0;
		case USB_REQ_SET_SEL:
			if(type!=(USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE)||value||index||length!=6U||state==USB_STATE_DEFAULT||g->gadget.speed<USB_SPEED_SUPER)
				RET(EINVAL);
			result->dispatch=false;
			result->internal=true;
			result->receive_sel=true;
			return 0;
		case USB_REQ_SET_ISOCH_DELAY:
			if(type!=(USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE)||index||length||state==USB_STATE_DEFAULT||g->gadget.speed<USB_SPEED_SUPER)RET(EINVAL);
			g->isoch_delay=value;
			result->dispatch=false;
			result->internal=true;
			return 0;
		case USB_REQ_SET_CONFIGURATION:
			if(type==(USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE)&&state==USB_STATE_ADDRESS)
				return dwc3_start_configuration_locked(g,2);
			return 0;
		default:return 0;
	}
}
