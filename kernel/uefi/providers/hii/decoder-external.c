/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-private.h"

#define EFI_HII_DECODER_NAME_LIMIT 4096U

typedef enum decoder_phase{
	DECODER_QUERY_NAMES,
	DECODER_QUERY_INFO,
	DECODER_QUERY_PIXELS,
}decoder_phase;

typedef struct decoder_arguments{
	uintn_t result;
	uint16_t names;
}decoder_arguments;

typedef struct decoder_operation{
	efi_protocol_view*views;
	size_t count;
	size_t cursor;
	efi_memory_region*raw;
	size_t raw_size;
	uintn_t arguments;
	efi_image_record*provider;
	efi_guid name;
	decoder_phase phase;
	unsigned method;
	uint64_t args[7];
	uintn_t handle;
	unsigned id;
}decoder_operation;

static const efi_guid decoder_guid=EFI_HII_IMAGE_DECODER_PROTOCOL_GUID;

static void returned_release(efi_hii_database*state,decoder_operation*operation){
	if(!operation->arguments||operation->phase==DECODER_QUERY_NAMES)return;
	decoder_arguments parameters={0};
	if(mm_copy_from_user(state->domain->mm,&parameters,operation->arguments,sizeof(parameters)))return;
	if(!parameters.result)return;
	if(operation->phase==DECODER_QUERY_PIXELS){
		efi_image_output output;
		size_t extent=0;
		if(efi_domain_pool_extent(state->domain,parameters.result,&extent)==EFI_SUCCESS&&
			!mm_copy_from_user(state->domain->mm,&output,parameters.result,sizeof(output))){
			uintn_t bitmap=(uintn_t)output.image.bitmap;
			if(bitmap<parameters.result||bitmap-parameters.result>=extent)(void)efi_domain_free_pool(state->domain,bitmap);
		}
	}
	(void)efi_domain_free_pool(state->domain,parameters.result);
	((decoder_arguments*)mm_phys_to_virt(operation->arguments))->result=0;
}

static void operation_release(efi_domain*domain,void*data,void*context){
	efi_hii_database*state=data;
	decoder_operation*operation=context;
	returned_release(state,operation);
	if(operation->raw)(void)efi_domain_release_region(domain,operation->raw);
	if(operation->arguments)(void)efi_domain_free_owned(domain,operation->arguments,1);
	efi_image_call_put(operation->provider);
	free(operation->views);
	free(operation);
}

static bool unchanged(efi_hii_database*state,decoder_operation*operation){
	efi_protocol_view*view=&operation->views[operation->cursor],current;
	return efi_protocol_view_get(state->domain,view->handle,&decoder_guid,&current)==EFI_SUCCESS&&
		current.interface==view->interface&&current.sequence==view->sequence;
}

static efi_status invoke(efi_provider_call*call,efi_hii_database*state,decoder_operation*operation){
	if(!unchanged(state,operation))return EFI_MEDIA_CHANGED;
	efi_hii_image_decoder_protocol protocol;
	uintn_t interface=operation->views[operation->cursor].interface;
	if(mm_copy_from_user(state->domain->mm,&protocol,interface,sizeof(protocol)))return EFI_INVALID_PARAMETER;
	uintn_t function;
	uintn_t args[5]={interface,mm_pinned_phys(operation->raw->memory),operation->raw_size,operation->arguments,0};
	unsigned count=4;
	if(operation->phase==DECODER_QUERY_NAMES){
		function=(uintn_t)protocol.get_name;
		args[1]=operation->arguments;
		args[2]=operation->arguments+offsetof(decoder_arguments,names);
		count=3;
	}else if(operation->phase==DECODER_QUERY_INFO)function=(uintn_t)protocol.get_info;
	else{
		function=(uintn_t)protocol.decode;
		count=5;
	}
	if(!efi_guest_address_valid(state->domain->mm,function))return EFI_INVALID_PARAMETER;
	efi_image_record*record=efi_provider_call_image_get(call,function);
	if(!operation->provider)operation->provider=efi_image_callback_pin(record);
	efi_status status=EFI_ACCESS_DENIED;
	if(operation->provider)status=efi_provider_call_upcall(call,record,function,args,count);
	efi_image_unref(record);
	return status;
}

static efi_status next_decoder(efi_provider_call*call,efi_hii_database*state,decoder_operation*operation){
	efi_image_call_put(operation->provider);
	operation->provider=NULL;
	decoder_arguments*arguments=(void*)mm_phys_to_virt(operation->arguments);
	for(;operation->cursor<operation->count;operation->cursor++){
		/* The built-in decoder already reported this stream unsupported. */
		if(operation->views[operation->cursor].interface==state->decoder_interface)continue;
		memzero(arguments,sizeof(*arguments));
		operation->phase=DECODER_QUERY_NAMES;
		efi_status status=invoke(call,state,operation);
		if(status==EFI_MEDIA_CHANGED)continue;
		return status;
	}
	return EFI_UNSUPPORTED;
}

static efi_status accept_info(efi_hii_database*state,decoder_operation*operation,uintn_t result){
	efi_image_decoder_info info;
	size_t extent=0;
	if(efi_domain_pool_extent(state->domain,result,&extent)!=EFI_SUCCESS||mm_copy_from_user(state->domain->mm,&info,result,sizeof(info)))
		return EFI_INVALID_PARAMETER;
	if(info.size<sizeof(info)||info.size>extent||!info.width||!info.height||
		(size_t)info.width*info.height>EFI_HII_IMAGE_PIXEL_LIMIT||memcmp(&info.decoder,&operation->name,sizeof(info.decoder)))return EFI_INVALID_PARAMETER;
	efi_image_output output={.width=info.width,.height=info.height};
	if(mm_copy_to_user(state->domain->mm,operation->args[3],&output,sizeof(output)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status accept_pixels(efi_hii_database*state,uintn_t result,efi_image_input*image){
	efi_image_output output;
	size_t extent=0;
	if(efi_domain_pool_extent(state->domain,result,&extent)!=EFI_SUCCESS||mm_copy_from_user(state->domain->mm,&output,result,sizeof(output)))
		return EFI_INVALID_PARAMETER;
	if(!output.width||!output.height||!output.image.bitmap||(size_t)output.width*output.height>EFI_HII_IMAGE_PIXEL_LIMIT)return EFI_INVALID_PARAMETER;
	uintn_t bitmap=(uintn_t)output.image.bitmap;
	size_t size=(size_t)output.width*output.height*sizeof(*output.image.bitmap),pixels_extent=0;
	bool contained=bitmap>=result&&bitmap-result<=extent&&size<=extent-(bitmap-result);
	if(!contained&&(efi_domain_pool_extent(state->domain,bitmap,&pixels_extent)!=EFI_SUCCESS||size>pixels_extent))return EFI_INVALID_PARAMETER;
	efi_graphics_output_blt_pixel*pixels=malloc(size);
	if(!pixels)return EFI_OUT_OF_RESOURCES;
	if(mm_copy_from_user(state->domain->mm,pixels,bitmap,size)){
		free(pixels);
		return EFI_INVALID_PARAMETER;
	}
	*image=(efi_image_input){0,output.width,output.height,pixels};
	return EFI_SUCCESS;
}

static efi_status operation_resume(efi_provider_call*call,void*data,void*context,efi_status status){
	efi_hii_database*state=data;
	decoder_operation*operation=context;
	if(!unchanged(state,operation))return EFI_MEDIA_CHANGED;
	decoder_arguments parameters;
	if(mm_copy_from_user(state->domain->mm,&parameters,operation->arguments,sizeof(parameters)))return EFI_INVALID_PARAMETER;
	if(operation->phase==DECODER_QUERY_NAMES){
		bool matches=false;
		if(status==EFI_SUCCESS&&parameters.names){
			if(parameters.names>EFI_HII_DECODER_NAME_LIMIT)return EFI_OUT_OF_RESOURCES;
			for(unsigned i=0;i<parameters.names;i++){
				efi_guid name;
				uintn_t address=parameters.result+(size_t)i*sizeof(name);
				if(address<parameters.result||mm_copy_from_user(state->domain->mm,&name,address,sizeof(name)))return EFI_INVALID_PARAMETER;
				if(!memcmp(&name,&operation->name,sizeof(name)))matches=true;
			}
		}
		if(!matches){
			operation->cursor++;
			return next_decoder(call,state,operation);
		}
		operation->phase=operation->method==EFI_HII_GET_IMAGE_INFO_EX?DECODER_QUERY_INFO:DECODER_QUERY_PIXELS;
		memzero((void*)mm_phys_to_virt(operation->arguments),sizeof(decoder_arguments));
		return invoke(call,state,operation);
	}
	/* Do not advance to a later capable decoder when the selected one fails. */
	if(status!=EFI_SUCCESS)return status;
	if(operation->phase==DECODER_QUERY_INFO)return accept_info(state,operation,parameters.result);
	efi_image_input image={0};
	status=accept_pixels(state,parameters.result,&image);
	if(status!=EFI_SUCCESS)return status;
	unsigned method=operation->method,id=operation->id;
	uintn_t handle=operation->handle;
	uint64_t args[7];
	memcpy(args,operation->args,sizeof(args));
	if(method==EFI_HII_GET_IMAGE_EX)status=efi_hii_image_snapshot_emit(state,handle,id,&image,args[3]);
	else{
		/* Release decoder ownership before the draw operation installs its own continuation. */
		status=efi_provider_call_unbind(call);
		if(status==EFI_SUCCESS)status=efi_hii_image_draw(call,state,&image,args[1],args[4],args[5],args[6]);
	}
	free(image.bitmap);
	return status;
}

static const efi_provider_continuation_ops operation_ops={.resume=operation_resume,.release=operation_release};

efi_status efi_hii_decoder_external(
	efi_provider_call*call,efi_hii_database*state,const efi_hii_image_view*view,uintn_t handle,unsigned id,unsigned method,const uint64_t*args
){
	if(view->type!=EFI_HII_IIBT_IMAGE_PNG&&view->type!=EFI_HII_IIBT_IMAGE_JPEG)return EFI_UNSUPPORTED;
	decoder_operation*operation=zalloc(sizeof(*operation));
	if(!operation)return EFI_OUT_OF_RESOURCES;
	operation->handle=handle;
	operation->id=id;
	operation->method=method;
	memcpy(operation->args,args,sizeof(operation->args));
	static const efi_guid png=EFI_HII_IMAGE_DECODER_NAME_PNG_GUID,jpeg=EFI_HII_IMAGE_DECODER_NAME_JPEG_GUID;
	operation->name=view->type==EFI_HII_IIBT_IMAGE_PNG?png:jpeg;
	efi_status status=efi_provider_call_bind(call,&operation_ops,operation);
	if(status!=EFI_SUCCESS){
		free(operation);
		return status;
	}
	operation->views=calloc(EFI_PROTOCOL_LIMIT,sizeof(*operation->views));
	if(!operation->views)return EFI_OUT_OF_RESOURCES;
	status=efi_protocol_views(state->domain,&decoder_guid,operation->views,EFI_PROTOCOL_LIMIT,&operation->count);
	if(status!=EFI_SUCCESS)return status;
	for(size_t i=1;i<operation->count;i++){
		efi_protocol_view current=operation->views[i];
		size_t at=i;
		while(at&&operation->views[at-1].sequence>current.sequence){
			operation->views[at]=operation->views[at-1];
			at--;
		}
		operation->views[at]=current;
	}
	status=efi_domain_allocate_owned(state->domain,efi_bs_data,1,VM_READ|VM_WRITE,&operation->arguments);
	if(status!=EFI_SUCCESS)return status;
	operation->raw_size=view->size;
	status=efi_domain_allocate_region(state->domain,efi_bs_data,view->size,VM_READ,&operation->raw);
	if(status!=EFI_SUCCESS)return status;
	memcpy(mm_pinned_data(operation->raw->memory),view->pixels,view->size);
	return next_decoder(call,state,operation);
}
