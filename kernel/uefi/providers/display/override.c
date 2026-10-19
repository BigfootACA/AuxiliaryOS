/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"display-private.h"
#include"../discovery.h"

typedef struct efi_edid_call_parameters{
	uintn_t child;
	uint32_t attributes;
	uintn_t size;
	uintn_t edid;
}efi_edid_call_parameters;

struct efi_display_override_request{
	unsigned refs;
	efi_domain*domain;
	efi_protocol_view source;
	uintn_t function;
	uintn_t parameters;
	uint64_t generation;
	uint8_t*edid;
	size_t size;
	uint32_t attributes;
	efi_status status;
	bool done;
};

static bool same_source(const efi_protocol_view*a,const efi_protocol_view*b){
	return a->handle==b->handle&&a->interface==b->interface&&a->sequence==b->sequence;
}

static void request_put(efi_display_override_request*request){
	if(!request||__atomic_sub_fetch(&request->refs,1,__ATOMIC_ACQ_REL))return;
	if(request->parameters)(void)efi_domain_free_owned(request->domain,request->parameters,1);
	free(request->edid);
	efi_domain*domain=request->domain;
	free(request);
	efi_domain_unref(domain);
}

static void request_release(efi_domain*domain,void*data){
	(void)domain;
	request_put(data);
}

static bool request_valid(efi_domain*domain,void*data){
	efi_display_override_request*request=data;
	efi_protocol_view source;
	uintn_t function=0;
	return efi_protocol_view_get(domain,request->source.handle,&gEfiEdidOverrideProtocolGuid,&source)==EFI_SUCCESS&&
		same_source(&source,&request->source)&&!mm_copy_from_user(domain->mm,&function,source.interface,sizeof(function))&&
		function==request->function;
}

static void request_complete(efi_domain*domain,void*data,efi_status status){
	efi_display_override_request*request=data;
	efi_edid_call_parameters parameters={0};
	if(!efi_event_live(domain))status=EFI_ABORTED;
	else if(mm_copy_from_user(domain->mm,&parameters,request->parameters,sizeof(parameters)))status=EFI_INVALID_PARAMETER;
	if(status==EFI_SUCCESS){
		uint32_t allowed=EFI_EDID_OVERRIDE_DONT_OVERRIDE|EFI_EDID_OVERRIDE_ENABLE_HOT_PLUG;
		if(parameters.attributes&~allowed||parameters.size>DISPLAY_EDID_MAX_SIZE||(!parameters.edid!=!parameters.size))
			status=EFI_INVALID_PARAMETER;
		else if(parameters.size){
			request->edid=malloc(parameters.size);
			if(!request->edid)status=EFI_OUT_OF_RESOURCES;
			else{
				status=efi_domain_consume_pool(domain,parameters.edid,request->edid,parameters.size);
				if(status==EFI_SUCCESS){
					parameters.edid=0;
					if(!display_edid_valid(request->edid,parameters.size))status=EFI_COMPROMISED_DATA;
				}
			}
		}
	}
	/* Only a matching AllocatePool record can be consumed; stale/foreign/owned pointers cannot be freed. */
	if(parameters.edid&&efi_event_live(domain))(void)efi_domain_consume_pool(domain,parameters.edid,NULL,0);
	request->status=status;
	request->size=parameters.size;
	request->attributes=parameters.attributes;
	__atomic_store_n(&request->done,true,__ATOMIC_RELEASE);
	efi_provider_discovery_schedule(domain);
}

static const efi_notification_call_ops request_ops={.validate=request_valid,.complete=request_complete,.release=request_release};

/* EDID override protocols installed, reinstalled or removed in any Runtime. */
static uint64_t override_changes;

void efi_display_override_changed(void){
	__atomic_add_fetch(&override_changes,1,__ATOMIC_ACQ_REL);
}

static int select_source(efi_display_state*state,efi_protocol_view*source,uintn_t*function,efi_image_record**image){
	*source=(efi_protocol_view){0};
	*function=0;
	*image=NULL;
	/* Each service call refreshes every display; without an override protocol
	 * that refresh must not scan the whole registry again until one changes. */
	uint64_t changes=__atomic_load_n(&override_changes,__ATOMIC_ACQUIRE);
	if(state->override_absent_valid&&state->override_absent==changes)return 0;
	size_t count=0;
	efi_status status=efi_protocol_views(state->domain,&gEfiEdidOverrideProtocolGuid,NULL,0,&count);
	if(status==EFI_SUCCESS){
		state->override_absent=changes;
		state->override_absent_valid=true;
		return 0;
	}
	state->override_absent_valid=false;
	if(status!=EFI_BUFFER_TOO_SMALL)return ECANCELED;
	if(count>EFI_PROTOCOL_LIMIT)return EOVERFLOW;
	efi_protocol_view*views=calloc(count,sizeof(*views));
	if(!views)return ENOMEM;
	status=efi_protocol_views(state->domain,&gEfiEdidOverrideProtocolGuid,views,count,&count);
	int result=status==EFI_BUFFER_TOO_SMALL?EAGAIN:status==EFI_SUCCESS?0:ECANCELED;
	if(!result)for(size_t i=0;i<count;i++){
		uintn_t entry=0;
		if(!views[i].interface||mm_copy_from_user(state->domain->mm,&entry,views[i].interface,sizeof(entry)))continue;
		uintn_t stub=state->stubs+EFI_DISPLAY_GET_EDID*EFI_PROVIDER_STUB_SIZE;
		if(views[i].interface==state->override_backing&&entry==stub)continue;
		efi_image_record*record=efi_image_code_owner_get(state->domain,entry);
		if(!record)record=efi_image_code_owner_get(state->domain,views[i].interface);
		if(!record)continue;
		if(!record->registered||!efi_image_notifications_ready(record)||!efi_guest_address_valid(state->domain->mm,entry)){
			efi_image_unref(record);
			continue;
		}
		*source=views[i];
		*function=entry;
		*image=record;
		break;
	}
	free(views);
	return result;
}

void efi_display_override_cancel(efi_display_state*state,efi_display_device*device){
	efi_display_override_request*request=device->override_request;
	if(!request)return;
	device->override_request=NULL;
	efi_notification_call_cancel(state->domain,(uintn_t)request);
	request_put(request);
}

static int queue_override(efi_display_state*state,efi_display_device*device,efi_image_record*image){
	efi_display_override_request*request=zalloc(sizeof(*request));
	if(!request)return ENOMEM;
	request->refs=2;
	request->domain=efi_domain_ref(state->domain);
	request->source=device->override_source;
	request->function=device->override_function;
	request->generation=device->override_generation;
	efi_status status=efi_domain_allocate_owned(state->domain,efi_bs_data,1,VM_READ|VM_WRITE,&request->parameters);
	if(status!=EFI_SUCCESS)goto fail;
	efi_edid_call_parameters parameters={.child=device->handle};
	memcpy((void*)mm_phys_to_virt(request->parameters),&parameters,sizeof(parameters));
	efi_notification_call call={
		.arguments={
			request->source.interface,request->parameters+offsetof(efi_edid_call_parameters,child),
			request->parameters+offsetof(efi_edid_call_parameters,attributes),
			request->parameters+offsetof(efi_edid_call_parameters,size),request->parameters+offsetof(efi_edid_call_parameters,edid),
		},
		.count=5,
		.ops=&request_ops,
		.data=request,
	};
	device->override_request=request;
	status=efi_notification_call_queue_scalars(state->domain,image,0,request->function,TPL_APPLICATION,(uintn_t)request,&call);
	if(status==EFI_SUCCESS)return 0;
	device->override_request=NULL;
	device->override_checked=true;
fail:
	request_put(request);
	request_put(request);
	return status==EFI_OUT_OF_RESOURCES?ENOMEM:status==EFI_ABORTED?ECANCELED:0;
}

int efi_display_override_poll(efi_display_state*state,efi_display_device*device){
	efi_protocol_view source;
	uintn_t function;
	efi_image_record*image=NULL;
	int r=select_source(state,&source,&function,&image);
	if(r)return r;
	display_edid_snapshot snapshot;
	r=display_endpoint_edid_get(device->endpoint,&snapshot);
	if(r){
		efi_image_unref(image);
		return r;
	}
	uint64_t generation=snapshot.generation;
	display_edid_snapshot_put(&snapshot);
	bool changed=!same_source(&device->override_source,&source)||device->override_function!=function||device->override_generation!=generation;
	if(changed){
		efi_display_override_cancel(state,device);
		device->override_source=source;
		device->override_function=function;
		device->override_generation=generation;
		device->override_checked=false;
		device->guest_override_valid=false;
		device->edid_dirty=true;
		free(device->guest_edid);
		device->guest_edid=NULL;
		device->guest_edid_size=0;
	}
	efi_display_override_request*request=device->override_request;
	if(request&&__atomic_load_n(&request->done,__ATOMIC_ACQUIRE)){
		device->override_request=NULL;
		if(same_source(&request->source,&source)&&request->function==function&&request->generation==generation){
			device->override_checked=request->status!=EFI_ABORTED;
			device->guest_override_valid=request->status==EFI_SUCCESS;
			if(device->guest_override_valid){
				free(device->guest_edid);
				device->guest_edid=request->edid;
				request->edid=NULL;
				device->guest_edid_size=request->size;
				device->guest_edid_policy=request->attributes;
				device->edid_dirty=true;
			}
		}
		request_put(request);
	}
	if(image&&!device->override_checked&&!device->override_request)r=queue_override(state,device,image);
	efi_image_unref(image);
	return r;
}
