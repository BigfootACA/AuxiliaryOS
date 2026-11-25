/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"database-private.h"
#include"string-private.h"
#include"image-private.h"
#include"font-render-private.h"
#include"font-ex-private.h"
#include"config-private.h"
#include"keyword-private.h"

static const efi_guid database_guid=EFI_HII_DATABASE_PROTOCOL_GUID;
static const efi_guid string_guid=EFI_HII_STRING_PROTOCOL_GUID;
static const efi_guid image_guid=EFI_HII_IMAGE_PROTOCOL_GUID;
static const efi_guid image_ex_guid=EFI_HII_IMAGE_EX_PROTOCOL_GUID;
static const efi_guid decoder_guid=EFI_HII_IMAGE_DECODER_PROTOCOL_GUID;
static const efi_guid font_guid=EFI_HII_FONT_PROTOCOL_GUID;
static const efi_guid font_ex_guid=EFI_HII_FONT_EX_PROTOCOL_GUID;
static const efi_guid config_guid=EFI_HII_CONFIG_ROUTING_PROTOCOL_GUID;
static const efi_guid keyword_guid=EFI_CONFIG_KEYWORD_HANDLER_PROTOCOL_GUID;
static const efi_provider_continuation_ops operation_ops={
	.resume=efi_hii_operation_advance,
	.release=efi_hii_operation_release,
};

efi_status efi_hii_publish_packages(
	efi_provider_call*call,efi_hii_database*state,efi_hii_list*record,uint8_t**bytes,size_t size,
	const uint8_t*new_package,size_t new_size,efi_hii_database_method method
){
	if(record->mutation)return EFI_ACCESS_DENIED;
	if(state->bytes-record->size+size>EFI_HII_DATABASE_BYTES_LIMIT)return EFI_OUT_OF_RESOURCES;
	efi_hii_operation*operation=NULL;
	if(new_package){
		operation=zalloc(sizeof(*operation));
		if(!operation)return EFI_OUT_OF_RESOURCES;
		operation->method=method;
		operation->record=record;
		operation->tail=&operation->events;
		operation->notify_limit=state->sequence;
		efi_status status=efi_hii_event_package_append(operation,record,new_package,new_size,EFI_HII_DATABASE_NOTIFY_NEW_PACK);
		if(status==EFI_SUCCESS)status=efi_provider_call_bind(call,&operation_ops,operation);
		if(status!=EFI_SUCCESS){
			efi_hii_operation_release(state->domain,state,operation);
			return status;
		}
		operation->next=operation->events;
	}
	state->bytes=state->bytes-record->size+size;
	free(record->bytes);
	record->bytes=*bytes;
	*bytes=NULL;
	record->size=size;
	if(operation)return efi_hii_operation_advance(call,state,operation,EFI_SUCCESS);
	return EFI_SUCCESS;
}

static efi_status read_capacity(efi_hii_database*state,uintn_t address,uintn_t output,size_t*capacity){
	if(!efi_hii_output(state,address,sizeof(*capacity))||mm_copy_from_user(state->domain->mm,capacity,address,sizeof(*capacity))||
		(*capacity&&!output))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status list_lists(efi_hii_database*state,const uint64_t*args){
	if(!efi_hii_filter_valid(args[1],args[2],false))return EFI_INVALID_PARAMETER;
	efi_guid guid;
	if(args[2]&&mm_copy_from_user(state->domain->mm,&guid,args[2],sizeof(guid)))return EFI_INVALID_PARAMETER;
	size_t capacity=0;
	efi_status status=read_capacity(state,args[3],args[4],&capacity);
	if(status!=EFI_SUCCESS)return status;
	size_t count=0;
	uintn_t*handles=malloc(state->handles*sizeof(*handles));
	if(state->handles&&!handles)return EFI_OUT_OF_RESOURCES;
	for(list*l=list_first(state->lists);l;l=list_next(l)){
		container_val(record,l,efi_hii_list,node);
		if(!record->live)continue;
		bool found=args[1]==EFI_HII_PACKAGE_TYPE_ALL;
		for(size_t at=sizeof(efi_hii_package_list_header);!found&&at<record->size-sizeof(uint32_t);at+=efi_hii_package_size(record->bytes+at))
			found=efi_hii_package_matches(record->bytes+at,args[1],args[2]?&guid:NULL);
		if(found)handles[count++]=record->handle;
	}
	size_t bytes=count*sizeof(*handles);
	status=EFI_NOT_FOUND;
	if(count){
		if(capacity<bytes)status=EFI_BUFFER_TOO_SMALL;
		else if(!efi_hii_output(state,args[4],bytes)||mm_copy_to_user(state->domain->mm,args[4],handles,bytes))status=EFI_INVALID_PARAMETER;
		else status=EFI_SUCCESS;
		if(status!=EFI_INVALID_PARAMETER&&mm_copy_to_user(state->domain->mm,args[3],&bytes,sizeof(bytes)))status=EFI_INVALID_PARAMETER;
	}
	free(handles);
	return status;
}

efi_status efi_hii_export_copy(efi_hii_database*state,efi_hii_operation*operation){
	size_t bytes=0;
	for(size_t i=0;i<operation->export_count;i++)if(operation->exports[i]->live)bytes+=operation->exports[i]->size;
	if(!bytes)return EFI_NOT_FOUND;
	if(operation->capacity<bytes){
		if(mm_copy_to_user(state->domain->mm,operation->size_address,&bytes,sizeof(bytes)))return EFI_INVALID_PARAMETER;
		return EFI_BUFFER_TOO_SMALL;
	}
	if(!efi_hii_output(state,operation->output,bytes))return EFI_INVALID_PARAMETER;
	size_t offset=0;
	for(size_t i=0;i<operation->export_count;i++){
		efi_hii_list*record=operation->exports[i];
		if(!record->live)continue;
		if(mm_copy_to_user(state->domain->mm,operation->output+offset,record->bytes,record->size))return EFI_INVALID_PARAMETER;
		offset+=record->size;
	}
	if(mm_copy_to_user(state->domain->mm,operation->size_address,&bytes,sizeof(bytes)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status prepare_export(efi_hii_database*state,efi_hii_operation*operation,const uint64_t*args){
	efi_status status=read_capacity(state,args[2],args[3],&operation->capacity);
	if(status!=EFI_SUCCESS)return status;
	operation->size_address=args[2];
	operation->output=args[3];
	operation->exports=calloc(state->handles,sizeof(*operation->exports));
	if(state->handles&&!operation->exports)return EFI_OUT_OF_RESOURCES;
	for(list*l=list_first(state->lists);l;l=list_next(l)){
		container_val(record,l,efi_hii_list,node);
		if(!record->live||(args[1]&&record->handle!=args[1]))continue;
		operation->exports[operation->export_count++]=record;
		status=efi_hii_events_append(operation,record,record->bytes,record->size,NULL,0,EFI_HII_DATABASE_NOTIFY_EXPORT_PACK);
		if(status!=EFI_SUCCESS)return status;
	}
	return operation->export_count?EFI_SUCCESS:EFI_NOT_FOUND;
}

static efi_status prepare_new(efi_hii_database*state,efi_hii_operation*operation,const uint64_t*args){
	if(!efi_hii_output(state,args[3],sizeof(uintn_t))||(args[2]&&!efi_protocol_handle_valid(state->domain,args[2])))return EFI_INVALID_PARAMETER;
	if(state->handles>=EFI_HII_DATABASE_HANDLE_LIMIT)return EFI_OUT_OF_RESOURCES;
	uint8_t*bytes=NULL;
	size_t size=0;
	efi_status status=efi_hii_packages_read(state,args[1],&bytes,&size);
	if(status!=EFI_SUCCESS)return status;
	operation->replacement=bytes;
	for(list*l=list_first(state->lists);l;l=list_next(l)){
		container_val(record,l,efi_hii_list,node);
		if(record->live&&record->driver==args[2]&&!memcmp(record->bytes,bytes,sizeof(efi_guid)))return EFI_INVALID_PARAMETER;
	}
	status=efi_hii_packages_path(state,args[2],&operation->replacement,&size);
	if(status!=EFI_SUCCESS)return status;
	if(size>EFI_HII_DATABASE_BYTES_LIMIT-state->bytes)return EFI_OUT_OF_RESOURCES;
	status=efi_hii_keyboard_check_list(state,NULL,operation->replacement,size);
	if(status!=EFI_SUCCESS)return status;
	efi_hii_list*record=zalloc(sizeof(*record));
	if(!record)return EFI_OUT_OF_RESOURCES;
	record->handle=efi_hii_handle_new();
	record->driver=args[2];
	operation->record=record;
	status=efi_hii_events_append(operation,record,operation->replacement,size,NULL,0,EFI_HII_DATABASE_NOTIFY_NEW_PACK);
	if(status!=EFI_SUCCESS){
		operation->record=NULL;
		free(record);
		return status;
	}
	if(mm_copy_to_user(state->domain->mm,args[3],&record->handle,sizeof(record->handle))){
		operation->record=NULL;
		free(record);
		return EFI_INVALID_PARAMETER;
	}
	record->bytes=operation->replacement;
	record->size=size;
	record->live=true;
	operation->replacement=NULL;
	state->bytes+=size;
	state->handles++;
	list_obj_add(&state->lists,&record->node);
	return EFI_SUCCESS;
}

static efi_status prepare_mutation(efi_hii_database*state,efi_hii_operation*operation,const uint64_t*args){
	efi_hii_list*record=efi_hii_list_find(state,args[1]);
	if(!record)return EFI_NOT_FOUND;
	if(record->mutation)return EFI_ACCESS_DENIED;
	operation->record=record;
	uint8_t*input=NULL;
	size_t size=0;
	efi_status status=EFI_SUCCESS;
	if(operation->method==EFI_HII_UPDATE_LIST){
		status=efi_hii_packages_read(state,args[2],&input,&size);
		if(status!=EFI_SUCCESS)return status;
		status=efi_hii_packages_update(record,input,size,&operation->replacement,&operation->replacement_size);
		if(status!=EFI_SUCCESS)goto done;
		if(state->bytes-record->size+operation->replacement_size>EFI_HII_DATABASE_BYTES_LIMIT){
			status=EFI_OUT_OF_RESOURCES;
			goto done;
		}
		status=efi_hii_keyboard_check_list(state,record,operation->replacement,operation->replacement_size);
		if(status!=EFI_SUCCESS)goto done;
	}
	status=efi_hii_events_append(operation,record,record->bytes,record->size,input,size,EFI_HII_DATABASE_NOTIFY_REMOVE_PACK);
	if(status!=EFI_SUCCESS)goto done;
	if(input)status=efi_hii_events_append(operation,record,input,size,NULL,0,EFI_HII_DATABASE_NOTIFY_ADD_PACK);
	if(status==EFI_SUCCESS){
		record->mutation=operation;
		operation->phase=EFI_HII_OPERATION_COMMIT;
	}
done:
	free(input);
	return status;
}

static efi_status begin_database(efi_provider_call*call,efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	(void)domain;
	efi_hii_database*state=data;
	if(method==EFI_HII_KEYWORD_SET||method==EFI_HII_KEYWORD_GET)
		return args[0]==state->keyword_interface?
			efi_hii_keyword_method(call,state,method,args):EFI_INVALID_PARAMETER;
	if(method>=EFI_HII_CONFIG_EXTRACT&&method<EFI_HII_METHOD_COUNT){
		if(args[0]!=state->config_interface)return EFI_INVALID_PARAMETER;
		return efi_hii_config_method(call,state,method,args);
	}
	if(method>=EFI_HII_FONT_STRING_EX&&method<EFI_HII_CONFIG_EXTRACT){
		if(args[0]!=state->font_ex_interface)return EFI_INVALID_PARAMETER;
		return efi_hii_font_ex_method(call,state,method,args);
	}
	if(method>=EFI_HII_FONT_STRING&&method<EFI_HII_FONT_STRING_EX){
		if(args[0]!=state->font_interface)return EFI_INVALID_PARAMETER;
		return efi_hii_font_method(call,state,method,args);
	}
	if(method>=EFI_HII_DECODER_GET_NAME&&method<EFI_HII_FONT_STRING){
		if(args[0]!=state->decoder_interface)return EFI_INVALID_PARAMETER;
		return efi_hii_decoder_method(state,method,args);
	}
	if(method>=EFI_HII_NEW_IMAGE_EX&&method<EFI_HII_DECODER_GET_NAME){
		if(args[0]!=state->image_ex_interface)return EFI_INVALID_PARAMETER;
		return efi_hii_image_ex_method(call,state,method,args);
	}
	if(method>=EFI_HII_NEW_IMAGE&&method<EFI_HII_NEW_IMAGE_EX){
		if(args[0]!=state->image_interface)return EFI_INVALID_PARAMETER;
		return efi_hii_image_method(call,state,method,args);
	}
	if(method>=EFI_HII_DATABASE_METHOD_COUNT&&method<EFI_HII_NEW_IMAGE){
		if(args[0]!=state->string_interface)return EFI_INVALID_PARAMETER;
		return efi_hii_string_method(call,state,method,args);
	}
	if(args[0]!=state->interface)return EFI_INVALID_PARAMETER;
	switch(method){
		case EFI_HII_LIST_LISTS:return list_lists(state,args);
		case EFI_HII_REGISTER_NOTIFY:case EFI_HII_UNREGISTER_NOTIFY:
			return efi_hii_notifications_method(call,state,method,args);
		case EFI_HII_FIND_LAYOUTS:case EFI_HII_GET_LAYOUT:case EFI_HII_SET_LAYOUT:
			return efi_hii_keyboard_method(state,method,args);
		case EFI_HII_GET_DRIVER:{
			if(!efi_hii_output(state,args[2],sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
			efi_hii_list*record=efi_hii_list_find(state,args[1]);
			if(!record)return args[1]?EFI_NOT_FOUND:EFI_INVALID_PARAMETER;
			if(mm_copy_to_user(state->domain->mm,args[2],&record->driver,sizeof(record->driver)))return EFI_INVALID_PARAMETER;
			return EFI_SUCCESS;
		}
		case EFI_HII_NEW_LIST:case EFI_HII_REMOVE_LIST:case EFI_HII_UPDATE_LIST:case EFI_HII_EXPORT_LISTS:break;
		default:return EFI_UNSUPPORTED;
	}
	efi_hii_operation*operation=zalloc(sizeof(*operation));
	if(!operation)return EFI_OUT_OF_RESOURCES;
	operation->method=method;
	operation->tail=&operation->events;
	operation->notify_limit=state->sequence;
	efi_status status=efi_provider_call_bind(call,&operation_ops,operation);
	if(status!=EFI_SUCCESS){
		free(operation);
		return status;
	}
	if(method==EFI_HII_NEW_LIST)status=prepare_new(state,operation,args);
	else if(method==EFI_HII_EXPORT_LISTS)status=prepare_export(state,operation,args);
	else status=prepare_mutation(state,operation,args);
	if(status!=EFI_SUCCESS)return status;
	operation->next=operation->events;
	return efi_hii_operation_advance(call,state,operation,EFI_SUCCESS);
}

static unsigned argument_count(unsigned method){
	switch(method){
		case EFI_HII_NEW_LIST:return 4;
		case EFI_HII_REMOVE_LIST:return 2;
		case EFI_HII_UPDATE_LIST:return 3;
		case EFI_HII_LIST_LISTS:return 5;
		case EFI_HII_EXPORT_LISTS:return 4;
		case EFI_HII_REGISTER_NOTIFY:return 6;
		case EFI_HII_UNREGISTER_NOTIFY:return 2;
		case EFI_HII_FIND_LAYOUTS:return 3;
		case EFI_HII_GET_LAYOUT:return 4;
		case EFI_HII_SET_LAYOUT:return 2;
		case EFI_HII_GET_DRIVER:return 3;
		case EFI_HII_NEW_STRING:return 7;
		case EFI_HII_GET_STRING:return 7;
		case EFI_HII_SET_STRING:return 6;
		case EFI_HII_GET_LANGUAGES:return 4;
		case EFI_HII_GET_SECONDARY_LANGUAGES:return 5;
		case EFI_HII_NEW_IMAGE:case EFI_HII_GET_IMAGE:case EFI_HII_SET_IMAGE:return 4;
		case EFI_HII_DRAW_IMAGE:return 6;
		case EFI_HII_DRAW_IMAGE_ID:return 7;
		case EFI_HII_NEW_IMAGE_EX:case EFI_HII_GET_IMAGE_EX:case EFI_HII_SET_IMAGE_EX:case EFI_HII_GET_IMAGE_INFO_EX:return 4;
		case EFI_HII_DRAW_IMAGE_EX:return 6;
		case EFI_HII_DRAW_IMAGE_ID_EX:return 7;
		case EFI_HII_DECODER_GET_NAME:return 3;
		case EFI_HII_DECODER_GET_INFO:return 4;
		case EFI_HII_DECODER_DECODE:return 5;
		case EFI_HII_FONT_STRING:case EFI_HII_FONT_STRING_EX:return 10;
		case EFI_HII_FONT_STRING_ID:case EFI_HII_FONT_STRING_ID_EX:return 12;
		case EFI_HII_FONT_GET_GLYPH:case EFI_HII_FONT_GET_INFO:case EFI_HII_FONT_GET_GLYPH_EX:case EFI_HII_FONT_GET_INFO_EX:return 5;
		case EFI_HII_FONT_GET_GLYPH_INFO:return 4;
		case EFI_HII_CONFIG_EXTRACT:return 4;
		case EFI_HII_CONFIG_EXPORT:return 2;
		case EFI_HII_CONFIG_ROUTE:return 3;
		case EFI_HII_CONFIG_BLOCK_TO:return 6;
		case EFI_HII_CONFIG_TO_BLOCK:return 5;
		case EFI_HII_CONFIG_ALT:return 7;
		case EFI_HII_KEYWORD_SET:return 4;
		case EFI_HII_KEYWORD_GET:return 6;
		default:return 0;
	}
}

static void destroy_database(efi_domain*domain,void*data){
	efi_hii_database*state=data;
	efi_hii_image_views_clear(domain,state);
	efi_hii_font_cursors_clear(state);
	while(state->lists){
		container_val(record,list_first(state->lists),efi_hii_list,node);
		list_obj_strip(&state->lists,&record->node);
		free(record->bytes);
		free(record);
	}
	while(state->notifications){
		container_val(notify,list_first(state->notifications),efi_hii_notify,node);
		list_obj_strip(&state->notifications,&notify->node);
		efi_image_unref(notify->image);
		free(notify);
	}
	efi_hii_keyboard_clear(domain);
	if(state->handle)efi_protocol_remove_handle(domain,state->handle);
	if(state->interface)(void)efi_domain_free_owned(domain,state->interface,1);
	if(state->decoder_names)(void)efi_domain_free_owned(domain,state->decoder_names,1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

static int create_database(efi_domain*domain,void**out){
	efi_hii_database*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	state->domain=domain;
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_HII_DATABASE,EFI_HII_METHOD_COUNT,&state->stubs);
	if(status!=EFI_SUCCESS)goto fail;
	status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->interface);
	if(status!=EFI_SUCCESS)goto fail;
	uintn_t*methods=(void*)mm_phys_to_virt(state->interface);
	for(unsigned i=0;i<EFI_HII_METHOD_COUNT;i++)methods[i]=state->stubs+(uintn_t)i*EFI_PROVIDER_STUB_SIZE;
	state->string_interface=state->interface+sizeof(efi_hii_database_protocol);
	state->image_interface=state->string_interface+sizeof(efi_hii_string_protocol);
	state->image_ex_interface=state->image_interface+sizeof(efi_hii_image_protocol);
	state->decoder_interface=state->image_ex_interface+sizeof(efi_hii_image_ex_protocol);
	state->font_interface=state->decoder_interface+sizeof(efi_hii_image_decoder_protocol);
	state->font_ex_interface=state->font_interface+sizeof(efi_hii_font_protocol);
	state->config_interface=state->font_ex_interface+sizeof(efi_hii_font_ex_protocol);
	state->keyword_interface=state->config_interface+sizeof(efi_hii_config_routing_protocol);
	uintn_t*keyword_methods=(void*)mm_phys_to_virt(state->keyword_interface);
	keyword_methods[0]=state->stubs+EFI_HII_KEYWORD_SET*EFI_PROVIDER_STUB_SIZE;
	keyword_methods[1]=state->stubs+EFI_HII_KEYWORD_GET*EFI_PROVIDER_STUB_SIZE;
	status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ,&state->decoder_names);
	if(status!=EFI_SUCCESS)goto fail;
	static const efi_guid names[]={EFI_HII_IMAGE_DECODER_NAME_PNG_GUID,EFI_HII_IMAGE_DECODER_NAME_JPEG_GUID};
	memcpy((void*)mm_phys_to_virt(state->decoder_names),names,sizeof(names));
	state->handle=state->interface;
	efi_protocol_binding pairs[]={
		{database_guid,state->interface},{string_guid,state->string_interface},{image_guid,state->image_interface},
		{image_ex_guid,state->image_ex_interface},{decoder_guid,state->decoder_interface},
		{font_guid,state->font_interface},
		{font_ex_guid,state->font_ex_interface},
		{config_guid,state->config_interface},
		{keyword_guid,state->keyword_interface},
	};
	status=efi_protocol_install_many(domain,&state->handle,pairs,ARRAY_SIZE(pairs),false,false,NULL,NULL);
	if(status!=EFI_SUCCESS)goto fail;
	*out=state;
	return 0;
fail:
	destroy_database(domain,state);
	return status==EFI_OUT_OF_RESOURCES?ENOMEM:status==EFI_INVALID_PARAMETER?EFAULT:EIO;
}

static void image_remove(efi_domain*domain,void*data,efi_image_record*image){
	(void)domain;
	efi_hii_notifications_image_remove(data,image);
}

static const efi_provider_ops database_provider={
	.type=EFI_PROVIDER_HII_DATABASE,
	.create=create_database,
	.destroy=destroy_database,
	.quiesce=efi_hii_image_views_clear,
	.image_remove=image_remove,
	.argument_count=argument_count,
	.begin=begin_database,
};

REGISTER_EFI_PROVIDER(database_provider);
