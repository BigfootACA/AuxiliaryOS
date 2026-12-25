/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "usb-hub-handoff-test"
#include<kernel/tests/selftest.h>
#include<kernel/task/handoff.h>
#include<kernel/usb/usb.h>
#include<kernel/time/timer.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<stdlib.h>
#include<string.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static int copy_descriptor(usb_urb*urb,const uint8_t*data,size_t length){
	urb->actual_length=MIN(length,urb->transfer_buffer_length);
	memcpy(urb->transfer_buffer,data,urb->actual_length);
	return 0;
}

static int submit(usb_hcd*hcd,usb_urb*urb){
	static const uint8_t device_descriptor[]={
		18,USB_DT_DEVICE,0,2,USB_CLASS_HUB,0,0,64,0x34,0x12,0x79,0x56,0,1,0,0,0,1,
	};
	static const uint8_t configuration[]={
		9,USB_DT_CONFIG,25,0,1,1,0,USB_CONFIG_ATT_ONE,0,
		9,USB_DT_INTERFACE,0,0,1,USB_CLASS_HUB,0,0,0,
		7,USB_DT_ENDPOINT,0x81,USB_ENDPOINT_XFER_INT,1,0,12,
	};
	static const uint8_t hub_descriptor[]={9,USB_DT_HUB,1,0,0,0,0,0,0xff};
	if(urb->type!=USB_TRANSFER_CONTROL)return EPIPE;
	unsigned type=urb->setup_packet.bRequestType&USB_TYPE_MASK;
	unsigned descriptor=usb_get_le16(&urb->setup_packet.wValue)>>8;
	if(urb->setup_packet.bRequest==USB_REQ_GET_DESCRIPTOR){
		if(type==USB_TYPE_CLASS&&descriptor==USB_DT_HUB)
			return copy_descriptor(urb,hub_descriptor,sizeof(hub_descriptor));
		if(type==USB_TYPE_STANDARD&&descriptor==USB_DT_DEVICE)
			return copy_descriptor(urb,device_descriptor,sizeof(device_descriptor));
		if(type==USB_TYPE_STANDARD&&descriptor==USB_DT_CONFIG)
			return copy_descriptor(urb,configuration,sizeof(configuration));
		return EPIPE;
	}
	if(type==USB_TYPE_CLASS&&urb->setup_packet.bRequest==USB_REQ_GET_STATUS){
		uint32_t*polls=hcd->data;
		__atomic_add_fetch(polls,1,__ATOMIC_RELEASE);
		memzero(urb->transfer_buffer,urb->transfer_buffer_length);
		urb->actual_length=urb->transfer_buffer_length;
		return 0;
	}
	if(type==USB_TYPE_CLASS&&urb->setup_packet.bRequest==USB_REQ_SET_FEATURE)return 0;
	if(type==USB_TYPE_STANDARD&&(urb->setup_packet.bRequest==USB_REQ_SET_ADDRESS||urb->setup_packet.bRequest==USB_REQ_SET_CONFIGURATION))return 0;
	return EPIPE;
}

static const usb_hcd_ops fixture_ops={.submit_urb=submit};

static bool wait_poll(const uint32_t*polls,uint32_t previous){
	selftest_wait_while_state(__atomic_load_n(polls,__ATOMIC_ACQUIRE)==previous,
		"hub_polls=%u previous=%u",__atomic_load_n(polls,__ATOMIC_ACQUIRE),previous){
		task_msleep(1);
	}
	return true;
}

static int selftest(void){
	/* A global freeze must not interrupt another controller's first probe. */
	if(cmdline_lookup("usb_hub_handoff_test")<0)return ENOTSUP;
	passed=failed=0;
	uint32_t polls=0;
	usb_hcd*hcd=zalloc(sizeof(*hcd));
	usb_device*hub=NULL;
	sched_handoff*handoff=NULL;
	bool registered=false;
	if(!check(hcd!=NULL,"allocate an independent Hub host fixture"))goto done;
	hcd->ops=&fixture_ops;
	hcd->data=&polls;
	strlcpy(hcd->bus.name,"usb-hub-handoff-fixture",sizeof(hcd->bus.name));
	if(!check(!usb_register_hcd(hcd),"register the Hub fixture host"))goto done;
	registered=true;
	if(!check(!usb_enumerate_device(hcd,NULL,1,USB_SPEED_HIGH,&hub)&&hub,"enumerate a Hub through the real USB class driver"))goto done;
	if(!check(hub->num_interfaces==1&&hub->interfaces[0].driver&&usb_get_intfdata(&hub->interfaces[0]),"the actual Hub driver owns the interface"))goto done;
	if(!check(wait_poll(&polls,__atomic_load_n(&polls,__ATOMIC_ACQUIRE)),"the actual Hub worker polls its downstream port"))goto done;
	handoff=sched_handoff_prepare();
	if(!check(handoff!=NULL,"prepare a handoff with the real Hub worker alive"))goto done;
	int error=sched_handoff_begin(handoff,selftest_wait_budget());
	if(!error)error=sched_handoff_freeze(handoff,selftest_wait_budget());
	if(check(!error,"the Hub acknowledges machine freeze at a lock-free idle boundary")){
		uint32_t previous=__atomic_load_n(&polls,__ATOMIC_ACQUIRE);
		task_msleep(300);
		check(__atomic_load_n(&polls,__ATOMIC_ACQUIRE)==previous,"frozen Hub polling cannot publish another control URB");
		sched_handoff_info info={0};
		check(!sched_handoff_query(handoff,&info)&&info.frozen==info.participants,"every participant remains frozen with the Hub present");
		check(!sched_handoff_cancel(handoff),"cancel the Hub handoff without disconnecting it");
		check(wait_poll(&polls,previous),"the same Hub worker resumes actual port polling after rollback");
	}
done:
	if(handoff){
		(void)sched_handoff_cancel(handoff);
		check(!sched_handoff_destroy(handoff),"release the Hub handoff transaction");
	}
	if(registered)check(!usb_unregister_hcd(hcd),"disconnect and join the Hub worker through normal host teardown");
	free(hcd);
	log_info("USB Hub handoff self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

#define CHAIN_LENGTH 10U

typedef struct hub_chain{
	uint32_t polls;
	uint32_t last;
}hub_chain;

/* One device that is a hub at every address, each with the next one on its port. */
static int chain_submit(usb_hcd*hcd,usb_urb*urb){
	hub_chain*chain=hcd->data;
	unsigned type=urb->setup_packet.bRequestType&USB_TYPE_MASK;
	if(urb->type==USB_TRANSFER_CONTROL&&type==USB_TYPE_CLASS){
		if(urb->setup_packet.bRequest==USB_REQ_CLEAR_FEATURE)return 0;
		if(urb->setup_packet.bRequest==USB_REQ_GET_STATUS&&urb->dev->address<CHAIN_LENGTH){
			static const uint8_t status[4]={
				USB_PORT_STAT_CONNECTION|USB_PORT_STAT_ENABLE,
				(USB_PORT_STAT_POWER|USB_PORT_STAT_HIGH_SPEED)>>8,
			};
			return copy_descriptor(urb,status,sizeof(status));
		}
	}
	if(urb->type==USB_TRANSFER_CONTROL&&type==USB_TYPE_STANDARD&&urb->setup_packet.bRequest==USB_REQ_SET_ADDRESS){
		uint32_t address=usb_get_le16(&urb->setup_packet.wValue);
		if(address>__atomic_load_n(&chain->last,__ATOMIC_ACQUIRE))
			__atomic_store_n(&chain->last,address,__ATOMIC_RELEASE);
	}
	return submit(hcd,urb);
}

static const usb_hcd_ops chain_ops={.submit_urb=chain_submit};

static int depth_selftest(void){
	passed=failed=0;
	hub_chain chain={0};
	usb_device*hub=NULL;
	usb_hcd*hcd=zalloc(sizeof(*hcd));
	if(!check(hcd!=NULL,"allocate a host for a chain of hubs"))return ENOMEM;
	hcd->ops=&chain_ops;
	hcd->data=&chain;
	strlcpy(hcd->bus.name,"usb-hub-depth-fixture",sizeof(hcd->bus.name));
	if(check(!usb_register_hcd(hcd),"register the host")){
		check(!usb_enumerate_device(hcd,NULL,1,USB_SPEED_HIGH,&hub)&&hub,"enumerate the first hub");
		/* Six hubs one behind the other, and a seventh that is not used as one. */
		if(!check(__atomic_load_n(&chain.last,__ATOMIC_ACQUIRE)==7,"a chain of high speed hubs ends at the depth the bus allows"))
			log_error("the last address given was %u",__atomic_load_n(&chain.last,__ATOMIC_ACQUIRE));
		check(!usb_unregister_hcd(hcd),"take the chain away");
	}
	free(hcd);
	log_info("USB Hub depth self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(usb_hub_depth,"usb-hub-depth","Hub chain length",depth_selftest,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(usb_hub_handoff,"usb-hub-handoff","Hub class polling freeze and rollback",selftest,SELFTEST_ALLOW_ENOTSUP);
