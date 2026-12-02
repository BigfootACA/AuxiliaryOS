/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "usb-test"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/usb/usb.h>
#include"usb-selftest-private.h"

typedef struct usb_gadget_test_state{
	device parent;
	usb_gadget gadget;
	usb_ep ep0;
	usb_ep ep1;
	usb_request*queued;
	unsigned enables;
	unsigned disables;
	unsigned queues;
	unsigned givebacks;
	unsigned binds;
	unsigned unbinds;
	unsigned starts;
	unsigned stops;
	unsigned pullups;
	unsigned disconnects;
	unsigned draws;
	unsigned drawn;
	int bind_unregister_result;
	int bind_delete_result;
	int completion_unregister_result;
	int completion_delete_result;
	bool pullup;
	bool delay_configuration;
	bool delay_interface;
}usb_gadget_test_state;

static usb_gadget_test_state*gadget_test_state(usb_ep*ep){
	return ep&&ep->gadget?ep->gadget->controller_data:NULL;
}

static int gadget_test_ep_enable(
	usb_ep*ep,const usb_endpoint_descriptor*desc,const usb_ss_endpoint_comp_descriptor*comp
){
	usb_gadget_test_state*state=gadget_test_state(ep);
	(void)desc,(void)comp;
	if(state)state->enables++;
	return 0;
}

static int gadget_test_ep_disable(usb_ep*ep){
	usb_gadget_test_state*state=gadget_test_state(ep);
	if(state)state->disables++;
	return 0;
}

static int gadget_test_ep_queue(usb_ep*ep,usb_request*request){
	usb_gadget_test_state*state=gadget_test_state(ep);
	if(!state)return ENODEV;
	if(state->queued)return EBUSY;
	state->queued=request,state->queues++;
	return 0;
}

static int gadget_test_ep_dequeue(usb_ep*ep,usb_request*request){
	usb_gadget_test_state*state=gadget_test_state(ep);
	if(!state||state->queued!=request)return ENOENT;
	state->queued=NULL;
	usb_gadget_giveback_request(ep,request,ECANCELED,0);
	return 0;
}

static int gadget_test_ep_halt(usb_ep*ep,bool value){
	(void)ep,(void)value;
	return 0;
}

static const usb_ep_ops gadget_test_ep_ops={
	.enable=gadget_test_ep_enable,
	.disable=gadget_test_ep_disable,
	.queue=gadget_test_ep_queue,
	.dequeue=gadget_test_ep_dequeue,
	.set_halt=gadget_test_ep_halt,
};

static int gadget_test_pullup(usb_gadget*gadget,bool connected){
	usb_gadget_test_state*state=gadget->controller_data;
	state->pullup=connected,state->pullups++;
	return 0;
}

static int gadget_test_start(usb_gadget*gadget,usb_gadget_driver*driver){
	usb_gadget_test_state*state=gadget->controller_data;
	(void)driver;
	state->starts++;
	return 0;
}

static int gadget_test_stop(usb_gadget*gadget){
	usb_gadget_test_state*state=gadget->controller_data;
	state->stops++;
	return 0;
}

static int gadget_test_vbus_draw(usb_gadget*gadget,unsigned milliamps){
	usb_gadget_test_state*state=gadget->controller_data;
	state->draws++;
	state->drawn=milliamps;
	return 0;
}

static const usb_gadget_ops gadget_test_ops={
	.vbus_draw=gadget_test_vbus_draw,
	.pullup=gadget_test_pullup,
	.udc_start=gadget_test_start,
	.udc_stop=gadget_test_stop,
};

static int gadget_test_bind(usb_gadget*gadget,usb_gadget_driver*driver){
	usb_gadget_test_state*state=gadget->controller_data;
	state->binds++;
	state->bind_unregister_result=usb_gadget_unregister_driver(driver);
	state->bind_delete_result=usb_del_gadget_udc(gadget);
	return 0;
}

static void gadget_test_unbind(usb_gadget*gadget){
	usb_gadget_test_state*state=gadget->controller_data;
	state->unbinds++;
}

static int gadget_test_setup(usb_gadget*gadget,const usb_ctrlrequest*request){
	usb_gadget_test_state*state=gadget->controller_data;
	if(request->bRequest==USB_REQ_SET_CONFIGURATION&&state->delay_configuration)return USB_GADGET_DELAYED_STATUS;
	if(request->bRequest==USB_REQ_SET_INTERFACE&&state->delay_interface)return USB_GADGET_DELAYED_STATUS;
	return 0;
}

static void gadget_test_disconnect(usb_gadget*gadget){
	usb_gadget_test_state*state=gadget->controller_data;
	state->disconnects++;
}

static void gadget_test_request_done(usb_ep*ep,usb_request*request){
	usb_gadget_test_state*state=gadget_test_state(ep);
	usb_gadget_driver*driver=state?state->gadget.driver:NULL;
	bool*called=request->context;
	if(state){
		state->queued=NULL;
		state->givebacks++;
		state->completion_unregister_result=usb_gadget_unregister_driver(driver);
		state->completion_delete_result=usb_del_gadget_udc(&state->gadget);
	}
	if(called)*called=true;
}

void test_gadget_framework(void){
	usb_gadget_test_state state;
	usb_gadget_driver driver;
	usb_endpoint_descriptor desc={
		.bLength=sizeof(desc),
		.bDescriptorType=USB_DT_ENDPOINT,
		.bEndpointAddress=USB_DIR_IN|1,
		.bmAttributes=USB_ENDPOINT_XFER_BULK,
		.wMaxPacketSize=64,
	};
	usb_ctrlrequest request;
	usb_request*usb_request=NULL;
	uint8_t response[2]={0},data=0;
	size_t response_length;
	bool internal,called=false;
	int r;
	memzero(&state,sizeof(state)),memzero(&driver,sizeof(driver));
	strlcpy(state.parent.id,"usb-gadget-selftest",sizeof(state.parent.id));
	state.ep0=(usb_ep){
		.name="ep0",
		.ops=&gadget_test_ep_ops,
		.caps={
			.type_control=true,
			.dir_in=true,
			.dir_out=true,
		},
	};
	state.ep1=(usb_ep){
		.name="ep1in",
		.ops=&gadget_test_ep_ops,
		.address=0x81,
		.maxpacket_limit=1024,
		.caps={
			.type_iso=true,
			.type_bulk=true,
			.type_int=true,
			.dir_in=true,
		},
	};
	state.gadget=(usb_gadget){
		.name="usb-gadget-selftest",
		.ops=&gadget_test_ops,
		.ep0=&state.ep0,
		.endpoints=&state.ep1,
		.max_speed=USB_SPEED_SUPER,
		.controller_data=&state,
	};
	driver=(usb_gadget_driver){
		.name="usb-gadget-selftest-function",
		.udc_name=state.gadget.name,
		.max_speed=USB_SPEED_SUPER,
		.bind=gadget_test_bind,
		.unbind=gadget_test_unbind,
		.setup=gadget_test_setup,
		.disconnect=gadget_test_disconnect,
	};
	r=usb_gadget_register_driver(&driver);
	check(r==0&&!state.binds,"register a UDC-specific gadget driver before the UDC");
	if(r)goto done;
	r=usb_add_gadget_udc(&state.parent,&state.gadget);
	check(
		r==0&&state.gadget.registered&&state.binds==1&&state.starts==1&&state.pullup&&
		state.bind_unregister_result==EBUSY&&state.bind_delete_result==EBUSY,
		"register the in-memory UDC and serialize gadget bind/start against removal"
	);
	if(r)goto done;
	check(
		usb_gadget_deactivate(&state.gadget)==0&&state.gadget.deactivated&&state.gadget.connected&&!state.pullup&&state.disconnects==1,
		"deactivate a connected gadget while preserving connection intent"
	);
	check(
		usb_gadget_activate(&state.gadget)==0&&!state.gadget.deactivated&&state.gadget.connected&&state.pullup,
		"reactivate a gadget and restore its pullup"
	);
	check(usb_ep_enable(&state.ep1,&desc,NULL)==0&&state.enables==1&&state.ep1.enabled,"enable a gadget endpoint");
	usb_request=usb_ep_alloc_request(&state.ep1);
	if(usb_request){
		usb_request->buf=&data,usb_request->length=1;
		usb_request->complete=gadget_test_request_done;
		usb_request->context=&called;
		r=usb_ep_queue(&state.ep1,usb_request);
		if(!r)usb_gadget_giveback_request(&state.ep1,usb_request,0,2);
		check(
			r==0&&called&&state.givebacks==1&&!usb_request->queued&&usb_request->status==0&&usb_request->actual==1&&
			state.completion_unregister_result==EBUSY&&state.completion_delete_result==EBUSY,
			"serialize gadget request completion against driver and UDC removal"
		);
		usb_ep_free_request(&state.ep1,usb_request),usb_request=NULL;
	}else check(false,"allocate a gadget endpoint request");
	usb_gadget_set_state(&state.gadget,USB_STATE_DEFAULT);
	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		.bRequest=USB_REQ_GET_CONFIGURATION,
		.wLength=1,
	};
	check(
		usb_gadget_dispatch_setup(&state.gadget,&request,response,sizeof(response),&response_length,&internal)==EINVAL,
		"reject GET_CONFIGURATION in the default state"
	);
	usb_gadget_set_state(&state.gadget,USB_STATE_ADDRESS);
	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		.bRequest=USB_REQ_GET_STATUS,
		.wIndex=usb_cpu_to_le16(0x100),
		.wLength=usb_cpu_to_le16(2),
	};
	check(
		usb_gadget_dispatch_setup(&state.gadget,&request,response,sizeof(response),&response_length,&internal)==EINVAL,
		"reject a malformed device-recipient GET_STATUS index"
	);
	state.delay_configuration=true;
	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		.bRequest=USB_REQ_SET_CONFIGURATION,
		.wValue=usb_cpu_to_le16(1),
	};
	r=usb_gadget_dispatch_setup(&state.gadget,&request,response,sizeof(response),&response_length,&internal);
	check(
		r==USB_GADGET_DELAYED_STATUS&&state.gadget.delayed_status_pending&&state.gadget.state==USB_STATE_ADDRESS,
		"defer configuration state until the EP0 status stage"
	);
	state.delay_configuration=false;
	check(
		usb_gadget_complete_delayed_status(&state.gadget,0)==0&&state.gadget.configuration==1&&state.gadget.state==USB_STATE_CONFIGURED,
		"commit delayed configuration status"
	);
	check(state.draws&&state.drawn==USB_GADGET_CONFIG_POWER_MA,
		"draw the declared configuration current below SuperSpeed");
	usb_gadget_udc_suspend(&state.gadget);
	check(state.drawn==USB_GADGET_SUSPEND_POWER_MA,"limit the draw to the suspend current");
	usb_gadget_udc_resume(&state.gadget);
	check(state.drawn==USB_GADGET_CONFIG_POWER_MA,"restore the configured draw on resume");
	state.gadget.speed=USB_SPEED_SUPER;
	state.drawn=0;
	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		.bRequest=USB_REQ_SET_CONFIGURATION,
		.wValue=usb_cpu_to_le16(1),
	};
	check(
		usb_gadget_dispatch_setup(&state.gadget,&request,response,sizeof(response),&response_length,&internal)==0&&
		state.drawn==USB_GADGET_CONFIG_POWER_MA,
		"draw the declared current when a SuperSpeed configuration completes at once"
	);
	state.gadget.speed=USB_SPEED_UNKNOWN;
	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		.bRequest=USB_REQ_SET_FEATURE,
		.wValue=usb_cpu_to_le16(USB_DEVICE_REMOTE_WAKEUP),
	};
	check(
		usb_gadget_dispatch_setup(&state.gadget,&request,response,sizeof(response),&response_length,&internal)==0&&state.gadget.remote_wakeup,
		"accept DEVICE_REMOTE_WAKEUP only in the configured state"
	);
	state.delay_interface=true;
	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_INTERFACE,
		.bRequest=USB_REQ_SET_INTERFACE,
		.wValue=usb_cpu_to_le16(3),
		.wIndex=usb_cpu_to_le16(2),
	};
	r=usb_gadget_dispatch_setup(&state.gadget,&request,response,sizeof(response),&response_length,&internal);
	check(
		r==USB_GADGET_DELAYED_STATUS&&usb_gadget_complete_delayed_status(&state.gadget,0)==0&&state.gadget.interface_alt[2]==3,
		"commit a delayed interface alternate setting"
	);
	state.delay_interface=false,state.delay_configuration=true;
	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		.bRequest=USB_REQ_SET_CONFIGURATION,
	};
	r=usb_gadget_dispatch_setup(&state.gadget,&request,response,sizeof(response),&response_length,&internal);
	request=(usb_ctrlrequest){
		.bRequestType=USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		.bRequest=USB_REQ_GET_CONFIGURATION,
		.wLength=1,
	};
	check(
		r==USB_GADGET_DELAYED_STATUS&&
		usb_gadget_dispatch_setup(&state.gadget,&request,response,sizeof(response),&response_length,&internal)==0&&
		usb_gadget_complete_delayed_status(&state.gadget,0)==ENOENT,
		"abort delayed status when a newer SETUP packet arrives"
	);
	check(usb_ep_disable(&state.ep1)==0&&state.disables==1,"disable a gadget endpoint");
	usb_gadget_udc_disconnect(&state.gadget);
	check(!state.drawn,"drop the draw on disconnect");
done:
	if(usb_request)usb_ep_free_request(&state.ep1,usb_request);
	if(driver.registered)
		check(usb_gadget_unregister_driver(&driver)==0&&state.stops==1&&state.unbinds==1,"stop and unbind a gadget driver");
	if(state.gadget.registered)check(usb_del_gadget_udc(&state.gadget)==0,"remove an in-memory gadget UDC");
}
