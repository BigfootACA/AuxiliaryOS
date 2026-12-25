/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "usb-composite"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/usb/usb-composite.h>
#include<kernel/ipc/ipcbus.h>
#include"composite.h"
#include <kernel/core/cmdline.h>
#include <kernel/core/boot.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>

static usb_composite_state composite;
static char function_selection[CMDLINE_VALUE_MAX];
static mutex composition_lock=mutex_initiator("usb-composition");
static bool composition_enabled=true;

REGISTER_CMDLINE(usb_gadget_functions) {
	.key = "usb_gadget_functions=", .type = cmd_cb_str,
	.target.ptr = function_selection, .val_len = sizeof(function_selection),
};

int usb_composite_select_drivers(const char *selection,
				const usb_function_driver **drivers, unsigned int *count)
{
	bool selected[USB_COMPOSITE_MAX_FUNCTIONS] = { 0 };
	unsigned int used = 0;

	if (!drivers || !count || *count > ARRAY_SIZE(selected))
		return EINVAL;
	if (!selection || !*selection)
		return 0;
	for (unsigned int i = 0; i < *count; i++)
		if (!drivers[i] || !drivers[i]->name)
			return EINVAL;
	for (const char *token = selection; *token;) {
		const char *end = strchr(token, ',');
		unsigned int match = *count;
		size_t length;

		if (!end)
			end = token + strlen(token);
		length = end - token;
		if (!length || (*end && !end[1]))
			return EINVAL;
		for (unsigned int i = 0; i < *count; i++)
			if (strlen(drivers[i]->name) == length &&
			    !memcmp(drivers[i]->name, token, length)) {
				match = i;
				break;
			}
		if (match == *count)
			return ENOENT;
		if (selected[match])
			return EEXIST;
		selected[match] = true;
		token = *end ? end + 1 : end;
	}
	for (unsigned int i = 0; i < *count; i++)
		if (selected[i])
			drivers[used++] = drivers[i];
	*count = used;
	return 0;
}

static usb_composite_state*composite_from_gadget(usb_gadget*gadget){
	return gadget?gadget->driver_data:NULL;
}

uint8_t usb_function_interface(const usb_function*function,unsigned relative){
	if(unlikely(!function||!function->driver||relative>=function->driver->interface_count))return UINT8_MAX;
	return (uint8_t)(function->first_interface+relative);
}

int usb_composite_ep0_queue(
	usb_function*function,void*buffer,size_t length,
	usb_request_complete_fn complete,void*context
){
	usb_composite_state*state;
	usb_request*request;
	if(
		unlikely(
			!function||!function->gadget||!buffer||
			!(state=composite_from_gadget(function->gadget))||
			!(request=state->control_request)
		)
	)return EINVAL;
	request->buf=buffer;
	request->length=length;
	request->complete=complete;
	request->context=context;
	request->zero=false;
	request->short_not_ok=false;
	return usb_ep_queue(function->gadget->ep0,request);
}

static bool composite_endpoint_matches(const usb_ep*ep,const usb_function_endpoint*requirement){
	if(!ep||!requirement||ep->claimed||!(ep->address&USB_ENDPOINT_NUMBER_MASK))return false;
	if(requirement->direction==USB_DIR_IN&&!ep->caps.dir_in)return false;
	if(requirement->direction==USB_DIR_OUT&&!ep->caps.dir_out)return false;
	switch(requirement->type){
		case USB_ENDPOINT_XFER_BULK:return ep->caps.type_bulk;
		case USB_ENDPOINT_XFER_INT:return ep->caps.type_int;
		case USB_ENDPOINT_XFER_ISOC:return ep->caps.type_iso;
		default:return false;
	}
}

static int composite_claim_endpoints(usb_function*function){
	const usb_function_driver*driver=function->driver;
	if(driver->endpoint_count>USB_FUNCTION_MAX_ENDPOINTS)return E2BIG;
	for(unsigned index=0;index<driver->endpoint_count;index++){
		usb_ep*ep;
		for(ep=function->gadget->endpoints;ep;ep=ep->next)
			if(composite_endpoint_matches(ep,&driver->endpoints[index]))break;
		if(!ep)return ENOSPC;
		ep->claimed=true;
		function->endpoints[index]=ep;
		function->endpoint_count++;
	}
	return 0;
}

static int composite_preflight(usb_gadget*gadget,const usb_function_driver**drivers,unsigned count){
	uint64_t used=0;
	for(unsigned i=0;i<count;i++)for(unsigned j=0;j<drivers[i]->endpoint_count;j++){
		unsigned index=0;
		usb_ep*ep;
		for(ep=gadget->endpoints;ep;ep=ep->next,index++){
			usb_ep candidate=*ep;
			if(index>=USB_MAX_ENDPOINTS)return E2BIG;
			candidate.claimed=false;
			if(!(used&(UINT64_C(1)<<index))&&composite_endpoint_matches(&candidate,&drivers[i]->endpoints[j]))break;
		}
		if(!ep)return ENOSPC;
		used|=UINT64_C(1)<<index;
	}
	return 0;
}

static void composite_release_endpoints(usb_function*function){
	if(!function)return;
	for(unsigned index=0;index<function->endpoint_count;index++){
		if(function->endpoints[index])function->endpoints[index]->claimed=false;
		function->endpoints[index]=NULL;
	}
	function->endpoint_count=0;
}

static int composite_insert_driver(
	const usb_function_driver*driver,
	const usb_function_driver**drivers,unsigned*count
){
	unsigned position;
	if(
		unlikely(
			!driver||!driver->name||!driver->name[0]||!driver->interface_count||
			!driver->describe||!driver->set_configuration||
			(driver->standalone&&!driver->optional)||
			(driver->device_identity&&!driver->standalone)||
			driver->endpoint_count>USB_FUNCTION_MAX_ENDPOINTS||
			(driver->endpoint_count&&!driver->endpoints)
		)
	)return EINVAL;
	if(*count>=USB_COMPOSITE_MAX_FUNCTIONS)return ENOSPC;
	for(position=0;position<*count;position++){
		if(!strcmp(drivers[position]->name,driver->name))return EEXIST;
		if(drivers[position]->order>driver->order)break;
	}
	memmove(&drivers[position+1U],&drivers[position],(*count-position)*sizeof(*drivers));
	drivers[position]=driver;
	(*count)++;
	return 0;
}

static int composite_collect_selection(
	const char*selection,const usb_function_driver**drivers,unsigned*count
){
	int r;
	*count=0;
	FOREACH_INITDATA(INITDATA_USB_FUNCTION,item){
		const usb_function_driver*driver=item.data->value;
		if(!selection[0]&&driver->optional&&!(driver->by_default&&driver->by_default()))continue;
		if((r=composite_insert_driver(driver,drivers,count))!=0)return r;
	}
	r = usb_composite_select_drivers(selection, drivers, count);
	if (r)
		return r;
	for(unsigned i=0;i<*count;i++)if(drivers[i]->standalone&&*count!=1)return EINVAL;
	for(unsigned i=0;i<*count;i++)if(drivers[i]->exclusive_group)
		for(unsigned j=0;j<i;j++)if(drivers[j]->exclusive_group&&
			!strcmp(drivers[i]->exclusive_group,drivers[j]->exclusive_group))return EBUSY;
	return *count?0:ENODEV;
}

static int composite_collect_drivers(const usb_function_driver**drivers,unsigned*count){
	return composite_collect_selection(function_selection,drivers,count);
}

static void composite_disable_functions(usb_composite_state*state){
	state->configuration=0;
	for(unsigned index=state->function_count;index>0;index--)
		(void)state->functions[index-1U].driver->set_configuration(&state->functions[index-1U],0);
}

static int composite_set_configuration(usb_composite_state*state,uint8_t configuration){
	int r;
	if(configuration>1U)return EINVAL;
	composite_disable_functions(state);
	if(!configuration)return 0;
	for(unsigned index=0;index<state->function_count;index++){
		usb_function*function=&state->functions[index];
		if((r=function->driver->set_configuration(function,configuration))!=0){
			for(;index>0;index--)
				(void)state->functions[index-1U].driver->set_configuration(&state->functions[index-1U],0);
			return r;
		}
	}
	state->configuration=configuration;
	return 0;
}

static usb_function*composite_find_interface(usb_composite_state*state,uint8_t interface){
	for(unsigned index=0;index<state->function_count;index++){
		usb_function*function=&state->functions[index];
		if(
			interface>=function->first_interface&&
			interface<function->first_interface+function->driver->interface_count
		)return function;
	}
	return NULL;
}

static int composite_queue_control(usb_composite_state*state,size_t length,uint16_t host_length){
	usb_request*request=state->control_request;
	request->buf=state->control_buffer;
	request->length=MIN(length,(size_t)host_length);
	request->complete=NULL;
	request->context=NULL;
	request->zero=length<host_length;
	request->short_not_ok=false;
	return usb_ep_queue(state->gadget->ep0,request);
}

int usb_composite_setup(usb_gadget*gadget,const usb_ctrlrequest*request){
	usb_composite_state*state=composite_from_gadget(gadget);
	usb_function*function;
	uint16_t value,index,length;
	size_t response_length;
	int r;
	if(unlikely(!state||!request))return EINVAL;
	value=usb_get_le16(&request->wValue);
	index=usb_get_le16(&request->wIndex);
	length=usb_get_le16(&request->wLength);
	if(
		request->bRequestType==(USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE)&&
		request->bRequest==USB_REQ_GET_DESCRIPTOR
	){
		r=usb_composite_copy_descriptor(
			state,(uint8_t)(value>>8),(uint8_t)value,index,
			state->control_buffer,sizeof(state->control_buffer),&response_length
		);
		if(r)return r;
		return composite_queue_control(state,response_length,length);
	}
	if(
		request->bRequestType==(USB_DIR_IN|USB_TYPE_VENDOR|USB_RECIP_DEVICE)||
		request->bRequestType==(USB_DIR_IN|USB_TYPE_VENDOR|USB_RECIP_INTERFACE)
	){
		r=usb_composite_vendor_request(
			state,request,state->control_buffer,sizeof(state->control_buffer),
			&response_length
		);
		if(r!=ENOTSUP){
			if(r)return r;
			return composite_queue_control(state,response_length,length);
		}
	}
	if((request->bRequestType&(USB_TYPE_MASK|USB_RECIP_MASK))==(USB_TYPE_VENDOR|USB_RECIP_DEVICE)){
		for(unsigned i=0;i<state->function_count;i++){
			function=&state->functions[i];
			if(!function->driver->device_setup)continue;
			r=function->driver->device_setup(function,request);
			if(r!=ENOTSUP)return r;
		}
	}
	if(
		request->bRequestType==(USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_INTERFACE)&&
		request->bRequest==USB_REQ_GET_STATUS
	){
		if(value||index>=state->interface_count||length!=2U)return EINVAL;
		state->control_buffer[0]=0;
		state->control_buffer[1]=0;
		return composite_queue_control(state,2U,length);
	}
	if(
		request->bRequestType==(USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE)&&
		request->bRequest==USB_REQ_SET_CONFIGURATION
	){
		if(index||length||value>1U)return EINVAL;
		return composite_set_configuration(state,(uint8_t)value);
	}
	if(
		request->bRequestType==(USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_INTERFACE)&&
		request->bRequest==USB_REQ_SET_INTERFACE
	){
		if(index>=state->interface_count||value>UINT8_MAX||length)return EINVAL;
		function=composite_find_interface(state,(uint8_t)index);
		if(!function||!function->driver->set_interface)return value?EINVAL:0;
		return function->driver->set_interface(function,(uint8_t)index,(uint8_t)value);
	}
	if((request->bRequestType&USB_RECIP_MASK)==USB_RECIP_INTERFACE){
		if(!state->configuration||index>=state->interface_count)return EINVAL;
		function=composite_find_interface(state,(uint8_t)index);
		if(function&&function->driver->setup)return function->driver->setup(function,request);
	}
	return ENOTSUP;
}

static void composite_disconnect(usb_gadget*gadget){
	usb_composite_state*state=composite_from_gadget(gadget);
	if(!state)return;
	for(unsigned index=state->function_count;index>0;index--){
		usb_function*function=&state->functions[index-1U];
		if(function->driver->disconnect)function->driver->disconnect(function);
		else (void)function->driver->set_configuration(function,0);
	}
}

static void composite_reset(usb_gadget*gadget){
	usb_composite_state*state=composite_from_gadget(gadget);
	if(!state)return;
	for(unsigned index=state->function_count;index>0;index--){
		usb_function*function=&state->functions[index-1U];
		if(function->driver->reset)function->driver->reset(function);
		else (void)function->driver->set_configuration(function,0);
	}
}

static int composite_bind(usb_gadget*gadget,usb_gadget_driver*driver){
	const usb_function_driver*drivers[USB_COMPOSITE_MAX_FUNCTIONS];
	usb_composite_state*state=&composite;
	unsigned count=0;
	int r;
	(void)driver;
	if(unlikely(!gadget||state->gadget))return EBUSY;
	memzero(state,sizeof(*state));
	state->gadget=gadget;
	gadget->driver_data=state;
	if(!(state->control_request=usb_ep_alloc_request(gadget->ep0))){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=composite_collect_drivers(drivers,&count))!=0)goto fail;
	for(unsigned index=0;index<count;index++){
		usb_function*function=&state->functions[index];
		const usb_function_driver*function_driver=drivers[index];
		if(state->interface_count+function_driver->interface_count>USB_MAX_INTERFACES){
			r=ENOSPC;
			goto fail;
		}
		function->driver=function_driver;
		function->gadget=gadget;
		function->first_interface=(uint8_t)state->interface_count;
		state->interface_count+=function_driver->interface_count;
		state->function_count++;
		if((r=composite_claim_endpoints(function))!=0)goto fail;
		if(function_driver->bind&&(r=function_driver->bind(function))!=0)goto fail;
		function->bound=true;
	}
	log_info(
		"bound %u functions with %u interfaces to %s",
		state->function_count,state->interface_count,gadget->name
	);
	return 0;
fail:
	for(unsigned index=state->function_count;index>0;index--){
		usb_function*function=&state->functions[index-1U];
		if(function->bound&&function->driver->unbind)function->driver->unbind(function);
		composite_release_endpoints(function);
	}
	if(state->control_request)usb_ep_free_request(gadget->ep0,state->control_request);
	memzero(state,sizeof(*state));
	gadget->driver_data=NULL;
	return r;
}

static void composite_unbind(usb_gadget*gadget){
	usb_composite_state*state=composite_from_gadget(gadget);
	if(!state)return;
	composite_disable_functions(state);
	for(unsigned index=state->function_count;index>0;index--){
		usb_function*function=&state->functions[index-1U];
		if(function->bound&&function->driver->unbind)function->driver->unbind(function);
		composite_release_endpoints(function);
	}
	if(state->control_request)usb_ep_free_request(gadget->ep0,state->control_request);
	memzero(state,sizeof(*state));
	gadget->driver_data=NULL;
}

static void composite_endpoint_cleared(usb_gadget*gadget,usb_ep*ep){
	usb_composite_state*state=composite_from_gadget(gadget);
	if(!state)return;
	for(unsigned i=0;i<state->function_count;i++){
		usb_function*function=&state->functions[i];
		if(!function->driver->endpoint_cleared)continue;
		for(unsigned j=0;j<function->endpoint_count;j++)if(function->endpoints[j]==ep){
			function->driver->endpoint_cleared(function,ep);
			return;
		}
	}
}

static usb_gadget_driver composite_driver={
	.name="auxiliary-composite-gadget",
	.udc_name=NULL,
	.max_speed=USB_SPEED_SUPER_PLUS,
	.bind=composite_bind,
	.unbind=composite_unbind,
	.setup=usb_composite_setup,
	.disconnect=composite_disconnect,
	.suspend=NULL,
	.resume=NULL,
	.reset=composite_reset,
	.endpoint_cleared=composite_endpoint_cleared,
};

int usb_composite_reenumerate(usb_function*function,bool(*activate)(usb_function*,bool)){
	usb_gadget*gadget;
	int r;
	if(!function||!activate)return EINVAL;
	/* Unbind may cancel the calling work while holding composition_lock. */
	if((r=mutex_trylock(&composition_lock)))return r;
	gadget=function->gadget;
	if(!gadget||composite_driver.gadget!=gadget||!function->bound){r=ENODEV;goto out;}
	if((r=usb_gadget_disconnect(gadget)))goto restore;
	task_msleep(100);
	if(!activate(function,true)){r=ENOTCONN;goto restore;}
	if(!(r=usb_gadget_connect(gadget)))goto out;
restore:
	activate(function,false);
	(void)usb_gadget_connect(gadget);
out:
	mutex_unlock(&composition_lock);
	return r;
}

int usb_composite_get_functions(char*selection,size_t capacity){
	const char*value;
	int r=0;
	if(!selection||!capacity)return EINVAL;
	mutex_lock_uninterruptible(&composition_lock);
	value=!composition_enabled?"none":function_selection[0]?function_selection:"default";
	if(strlen(value)>=capacity)r=ENOSPC;
	else strlcpy(selection,value,capacity);
	mutex_unlock(&composition_lock);
	return r;
}

int usb_composite_validate_functions(const char*selection){
	const usb_function_driver*drivers[USB_COMPOSITE_MAX_FUNCTIONS];
	unsigned count;
	if(!selection||!*selection||strlen(selection)>=sizeof(function_selection))return EINVAL;
	if(!strcmp(selection,"none"))return 0;
	return composite_collect_selection(!strcmp(selection,"default")?"":selection,drivers,&count);
}

bool usb_composite_is_configured(void){
	bool configured=false;
	mutex_lock_uninterruptible(&composition_lock);
	if(composite_driver.gadget){
		usb_gadget*gadget=composite_driver.gadget;
		spinlock_lock(&gadget->state_lock);
		configured=gadget->state==USB_STATE_CONFIGURED&&gadget->connected;
		spinlock_unlock(&gadget->state_lock);
	}
	mutex_unlock(&composition_lock);
	return configured;
}

static int composite_read_state(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	static const char*const speeds[]={"unknown","low-speed","full-speed","high-speed",
		"wireless","super-speed","super-speed-plus"};
	const usb_function_driver*drivers[USB_COMPOSITE_MAX_FUNCTIONS];
	usb_device_state state;
	usb_speed speed;
	unsigned count=0;
	int r=0;
	(void)read;(void)priv;
	mutex_lock_uninterruptible(&composition_lock);
	state=usb_gadget_link_state(&composite_driver,&speed);
	if(composition_enabled)r=composite_collect_drivers(drivers,&count);
	if(!r){
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"speed");
		ipcbus_write_string(w,(unsigned)speed<ARRAY_SIZE(speeds)?speeds[speed]:"unknown");
		ipcbus_write_key(w,"functions");ipcbus_write_map_begin(w);
		FOREACH_INITDATA(INITDATA_USB_FUNCTION,item){
			const usb_function_driver*driver=item.data->value;
			const char*status="disabled";
			for(unsigned i=0;i<count;i++)if(drivers[i]==driver){
				status=state==USB_STATE_CONFIGURED?"configured":
					state==USB_STATE_SUSPENDED?"suspended":"selected";
				break;
			}
			ipcbus_write_key(w,driver->name);ipcbus_write_string(w,status);
		}
		ipcbus_write_map_end(w);
		ipcbus_write_map_end(w);
	}
	mutex_unlock(&composition_lock);
	return r?:w->error;
}

static void composite_publish_state(void){
	ipcbus_kproperty*property;
	int r=ipcbus_kproperty_create_lazy("/kernel/usb/gadget","State",IPCBUS_PROP_READONLY,
		IPCBUS_SYSTEM_ONLY|0444,NULL,composite_read_state,NULL,&property);
	if(r)log_error("gadget state unavailable: %s",strerror(r));
}

REGISTER_TASK_INIT(composite_publish_state);

int usb_composite_set_functions_until(const char*selection,uint64_t deadline,bool*restore_failed){
	const usb_function_driver*drivers[USB_COMPOSITE_MAX_FUNCTIONS];
	char previous[CMDLINE_VALUE_MAX];
	const char*next;
	unsigned count;
	usb_gadget*previous_gadget;
	bool enabled,previous_enabled,registered;
	int r,restore;
	if(restore_failed)*restore_failed=false;
	if(!selection||!*selection||strlen(selection)>=sizeof(function_selection))return EINVAL;
	mutex_lock_uninterruptible(&composition_lock);
	if(deadline&&timer_read_milliseconds()>=deadline){r=ETIMEDOUT;goto out;}
	enabled=strcmp(selection,"none")!=0;
	next=!strcmp(selection,"default")?"":selection;
	if(enabled&&(r=composite_collect_selection(next,drivers,&count)))goto out;
	previous_gadget=composite_driver.gadget;
	if(enabled&&previous_gadget&&(r=composite_preflight(previous_gadget,drivers,count))){
		log_warn("composition '%s' needs unavailable endpoints: %s",selection,strerror(r));
		goto out;
	}
	strlcpy(previous,function_selection,sizeof(previous));
	previous_enabled=composition_enabled;
	registered=composite_driver.registered;
	if(registered){
		/* Stop completions before unregister checks callback references. */
		r=previous_gadget?usb_gadget_disconnect(previous_gadget):0;
		if(!r)r=usb_gadget_unregister_driver(&composite_driver);
		if(r){
			log_error("stop composition failed: %s",strerror(r));
			if(previous_gadget){
				restore=usb_gadget_connect(previous_gadget);
				if(restore){
					log_error("reconnect previous composition failed: %s",strerror(restore));
					goto failed_restore;
				}
			}
			goto out;
		}
	}
	composition_enabled=enabled;
	strlcpy(function_selection,next,sizeof(function_selection));
	r=enabled?usb_gadget_register_driver(&composite_driver):0;
	if(!r&&enabled&&previous_gadget&&!composite_driver.bound)r=ENOSPC;
	if(!r)goto out;
	log_error("bind composition '%s' failed: %s; restoring previous",selection,strerror(r));
	if(composite_driver.registered){
		restore=usb_gadget_unregister_driver(&composite_driver);
		if(restore){
			log_error("retire failed composition: %s",strerror(restore));
			goto failed_restore;
		}
	}
	strlcpy(function_selection,previous,sizeof(function_selection));
	composition_enabled=previous_enabled;
	if(registered){
		restore=usb_gadget_register_driver(&composite_driver);
		if(restore){
			log_error("restore composition failed: %s",strerror(restore));
			goto failed_restore;
		}
	}
	goto out;
failed_restore:
	if(restore_failed)*restore_failed=true;
out:
	mutex_unlock(&composition_lock);
	return r;
}

int usb_composite_set_functions(const char*selection){
	return usb_composite_set_functions_until(selection,0,NULL);
}

static void composite_register(void){
	int r;

	if (kernel_charger_mode() && strcmp(function_selection, "adb")) {
		composition_enabled = false;
		return;
	}
	r = usb_gadget_register_driver(&composite_driver);
	if(r&&r!=EEXIST)log_error("register composite gadget failed: %s",strerror(r));
}

REGISTER_PROBE_INIT(composite_register);
