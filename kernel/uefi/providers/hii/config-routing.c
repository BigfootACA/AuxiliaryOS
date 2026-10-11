/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"config-private.h"

typedef struct config_access_outputs{
	uintn_t progress;
	uintn_t result;
}config_access_outputs;

typedef struct config_routing_call{
	unsigned method;
	uint64_t args[4];
	char16*text;
	size_t units;
	size_t start;
	efi_hii_config_header header;
	efi_hii_config_buffer result;
	efi_protocol_view*views;
	size_t count;
	size_t cursor;
	efi_protocol_view selected;
	efi_protocol_view path_view;
	void*path;
	size_t path_size;
	size_t direct_count;
	efi_memory_region*request;
	uintn_t outputs;
	efi_image_record*provider;
}config_routing_call;

static const efi_guid access_guid=EFI_HII_CONFIG_ACCESS_PROTOCOL_GUID;

static void returned_release(efi_hii_database*state,config_routing_call*operation){
	if(!operation->outputs)return;
	config_access_outputs*outputs=(void*)mm_phys_to_virt(operation->outputs);
	if(outputs->result)(void)efi_domain_free_pool(state->domain,outputs->result);
	memzero(outputs,sizeof(*outputs));
}

static void operation_release(efi_domain*domain,void*data,void*context){
	efi_hii_database*state=data;
	config_routing_call*operation=context;
	returned_release(state,operation);
	if(operation->request)(void)efi_domain_release_region(domain,operation->request);
	if(operation->outputs)(void)efi_domain_free_owned(domain,operation->outputs,1);
	efi_image_call_put(operation->provider);
	efi_hii_config_header_free(&operation->header);
	free(operation->path);
	free(operation->views);
	free(operation->text);
	free(operation->result.text);
	free(operation);
}

static efi_status progress(efi_hii_database*state,config_routing_call*operation,efi_status status,size_t index){
	if(operation->method==EFI_HII_CONFIG_EXPORT)return status;
	if(efi_hii_config_progress(state,operation->args[2],operation->args[1],index)!=EFI_SUCCESS)return EFI_INVALID_PARAMETER;
	return status;
}

static bool unchanged(efi_hii_database*state,const config_routing_call*operation){
	efi_protocol_view current;
	if(efi_protocol_view_get(state->domain,operation->selected.handle,&access_guid,&current)!=EFI_SUCCESS||
		current.interface!=operation->selected.interface||current.sequence!=operation->selected.sequence)return false;
	if(!operation->path_view.interface)return true;
	if(efi_protocol_view_get(state->domain,operation->selected.handle,&gEfiDevicePathProtocolGuid,&current)!=EFI_SUCCESS||
		current.interface!=operation->path_view.interface||current.sequence!=operation->path_view.sequence)return false;
	/* The public path bytes are writable independently of protocol reinstall. */
	void*path=NULL;
	size_t size=0;
	efi_status status=efi_protocol_read_path(state->domain,current.interface,&path,&size);
	bool equal=status==EFI_SUCCESS&&size==operation->path_size&&!memcmp(path,operation->path,size);
	free(path);
	return equal;
}

static efi_status returned_string(efi_hii_database*state,uintn_t address,char16**text,size_t*units){
	size_t extent=0;
	if(efi_domain_pool_extent(state->domain,address,&extent)!=EFI_SUCCESS)return EFI_INVALID_PARAMETER;
	size_t count=MIN(extent/sizeof(char16),EFI_HII_CONFIG_UNIT_LIMIT);
	for(size_t i=0;i<count;i++){
		char16 character;
		if(mm_copy_from_user(state->domain->mm,&character,address+i*sizeof(character),sizeof(character)))return EFI_INVALID_PARAMETER;
		if(character)continue;
		char16*copy=malloc((i+1)*sizeof(*copy));
		if(!copy)return EFI_OUT_OF_RESOURCES;
		if(mm_copy_from_user(state->domain->mm,copy,address,(i+1)*sizeof(*copy))){
			free(copy);
			return EFI_INVALID_PARAMETER;
		}
		*text=copy;
		*units=i;
		return EFI_SUCCESS;
	}
	return EFI_INVALID_PARAMETER;
}

static efi_status response_validate(config_routing_call*operation,const char16*text,size_t units){
	if(!units)return EFI_INVALID_PARAMETER;
	bool first=true;
	for(size_t at=0;at<units;){
		efi_hii_config_header header={0};
		size_t error=0;
		efi_status status=efi_hii_config_header_read(text,units,at,&header,&error);
		if(status==EFI_SUCCESS)status=efi_hii_config_body(text,&header,true,&error);
		if(status==EFI_SUCCESS&&operation->method!=EFI_HII_CONFIG_EXPORT){
			if(memcmp(&header.guid,&operation->header.guid,sizeof(efi_guid))||wcscmp(header.name,operation->header.name)||
				header.path_size!=operation->header.path_size||memcmp(header.path,operation->header.path,header.path_size)||
				(first&&header.alternate)||(!first&&!header.alternate))status=EFI_INVALID_PARAMETER;
		}
		if(status==EFI_SUCCESS&&operation->path&&
			(header.path_size!=operation->path_size||memcmp(header.path,operation->path,operation->path_size)))status=EFI_INVALID_PARAMETER;
		at=header.end<units?header.end+1:units;
		efi_hii_config_header_free(&header);
		if(status!=EFI_SUCCESS)return status;
		first=false;
	}
	return EFI_SUCCESS;
}

static efi_status advance(efi_provider_call*call,efi_hii_database*state,config_routing_call*operation){
	efi_image_call_put(operation->provider);
	operation->provider=NULL;
	if(operation->request){
		efi_status status=efi_domain_release_region(state->domain,operation->request);
		if(status!=EFI_SUCCESS)return status;
		operation->request=NULL;
	}
	free(operation->path);
	operation->path=NULL;
	operation->path_size=0;
	memzero(&operation->path_view,sizeof(operation->path_view));
	efi_hii_config_header_free(&operation->header);
	bool exporting=operation->method==EFI_HII_CONFIG_EXPORT,routing=operation->method==EFI_HII_CONFIG_ROUTE;
	if(exporting?operation->cursor==operation->count:operation->start==operation->units){
		efi_status status=EFI_SUCCESS;
		if(!routing)status=efi_hii_config_emit(state,operation->result.text,operation->result.units,operation->args[exporting?1:3]);
		return progress(state,operation,status,status==EFI_SUCCESS?operation->units:0);
	}
	if(exporting)operation->selected=operation->views[operation->cursor++];
	else{
		size_t error=operation->start?operation->start-1:0;
		efi_status status=efi_hii_config_header_read(operation->text,operation->units,operation->start,&operation->header,&error);
		if(status==EFI_SUCCESS&&operation->header.alternate)status=EFI_INVALID_PARAMETER;
		if(status==EFI_SUCCESS)status=efi_hii_config_body(operation->text,&operation->header,routing,&error);
		if(status!=EFI_SUCCESS)return progress(state,operation,status,error);
		bool found=false;
		for(size_t i=0;i<operation->count;i++){
			efi_protocol_view path_view;
			if(efi_protocol_view_get(state->domain,operation->views[i].handle,&gEfiDevicePathProtocolGuid,&path_view)!=EFI_SUCCESS)continue;
			void*path=NULL;
			size_t size=0;
			status=efi_protocol_read_path(state->domain,path_view.interface,&path,&size);
			bool match=status==EFI_SUCCESS&&size==operation->header.path_size&&!memcmp(path,operation->header.path,size);
			free(path);
			if(!match)continue;
			operation->selected=operation->views[i];
			found=true;
			break;
		}
		if(!found){
			status=efi_hii_config_variable(state,operation->text,operation->start,&operation->header,routing,&operation->result,&error);
			if(status!=EFI_SUCCESS)return progress(state,operation,status,error);
			operation->start=operation->header.end<operation->units?operation->header.end+1:operation->units;
			return EFI_NOT_READY;
		}
		status=efi_domain_allocate_region(
			state->domain,efi_bs_data,(operation->header.end-operation->start+1)*sizeof(char16),VM_READ,&operation->request
		);
		if(status!=EFI_SUCCESS)return progress(state,operation,status,operation->start);
		char16*request=mm_pinned_data(operation->request->memory);
		memcpy(request,operation->text+operation->start,(operation->header.end-operation->start)*sizeof(char16));
		request[operation->header.end-operation->start]=0;
	}
	(void)efi_protocol_view_get(state->domain,operation->selected.handle,&gEfiDevicePathProtocolGuid,&operation->path_view);
	if(operation->path_view.interface){
		efi_status status=efi_protocol_read_path(state->domain,operation->path_view.interface,&operation->path,&operation->path_size);
		if(status!=EFI_SUCCESS)return progress(state,operation,status,operation->start);
	}
	if(!unchanged(state,operation))return progress(state,operation,EFI_MEDIA_CHANGED,operation->start);
	efi_hii_config_access_protocol protocol;
	if(mm_copy_from_user(state->domain->mm,&protocol,operation->selected.interface,sizeof(protocol)))
		return progress(state,operation,EFI_INVALID_PARAMETER,operation->start);
	uintn_t function=routing?(uintn_t)protocol.route_config:(uintn_t)protocol.extract_config;
	if(!efi_guest_address_valid(state->domain->mm,function))return progress(state,operation,EFI_INVALID_PARAMETER,operation->start);
	efi_image_record*record=efi_provider_call_image_get(call,function);
	operation->provider=efi_image_callback_pin(record);
	efi_image_unref(record);
	if(!operation->provider)return progress(state,operation,EFI_ACCESS_DENIED,operation->start);
	returned_release(state,operation);
	uintn_t args[]={operation->selected.interface,operation->request?mm_pinned_phys(operation->request->memory):0,
		operation->outputs+offsetof(config_access_outputs,progress),operation->outputs+offsetof(config_access_outputs,result)};
	return efi_provider_call_upcall(call,operation->provider,function,args,routing?3:4);
}

static efi_status advance_all(efi_provider_call*call,efi_hii_database*state,config_routing_call*operation){
	efi_status status;
	do{
		status=advance(call,state,operation);
	}while(status==EFI_NOT_READY);
	return status;
}

static efi_status operation_resume(efi_provider_call*call,void*data,void*context,efi_status status){
	efi_hii_database*state=data;
	config_routing_call*operation=context;
	if(!unchanged(state,operation))return progress(state,operation,EFI_MEDIA_CHANGED,operation->start);
	bool exporting=operation->method==EFI_HII_CONFIG_EXPORT,routing=operation->method==EFI_HII_CONFIG_ROUTE;
	config_access_outputs outputs;
	if(mm_copy_from_user(state->domain->mm,&outputs,operation->outputs,sizeof(outputs)))return EFI_INVALID_PARAMETER;
	size_t index=operation->start;
	if(!exporting){
		uintn_t base=mm_pinned_phys(operation->request->memory);
		size_t length=operation->header.end-operation->start;
		if(outputs.progress<base||(outputs.progress-base)%sizeof(char16)||(outputs.progress-base)/sizeof(char16)>length)
			return progress(state,operation,EFI_INVALID_PARAMETER,index);
		size_t offset=(outputs.progress-base)/sizeof(char16);
		if(status==EFI_SUCCESS&&offset!=length)return progress(state,operation,EFI_INVALID_PARAMETER,index);
		if(status!=EFI_SUCCESS&&offset&&offset!=length&&operation->text[index+offset]!='&'&&
			!(status==EFI_NOT_FOUND&&operation->text[index+offset]=='G'))return progress(state,operation,EFI_INVALID_PARAMETER,index);
		index+=offset;
	}
	if(status!=EFI_SUCCESS){
		if(exporting&&(status==EFI_UNSUPPORTED||status==EFI_NOT_FOUND)){
			returned_release(state,operation);
			return advance_all(call,state,operation);
		}
		return progress(state,operation,status,index);
	}
	if(!routing){
		char16*result=NULL;
		size_t units=0;
		status=returned_string(state,outputs.result,&result,&units);
		if(status==EFI_SUCCESS)status=response_validate(operation,result,units);
		if(status==EFI_SUCCESS&&operation->result.units)status=efi_hii_config_append(&operation->result,L"&",1);
		if(status==EFI_SUCCESS)status=efi_hii_config_append(&operation->result,result,units);
		free(result);
		if(status!=EFI_SUCCESS)return progress(state,operation,status,operation->start);
	}
	returned_release(state,operation);
	if(!exporting)operation->start=operation->header.end<operation->units?operation->header.end+1:operation->units;
	return advance_all(call,state,operation);
}

static const efi_provider_continuation_ops operation_ops={.resume=operation_resume,.release=operation_release};

efi_status efi_hii_config_method(efi_provider_call*call,efi_hii_database*state,unsigned method,const uint64_t*args){
	if(method==EFI_HII_CONFIG_BLOCK_TO||method==EFI_HII_CONFIG_TO_BLOCK)return efi_hii_config_block(state,method,args);
	if(method==EFI_HII_CONFIG_ALT)return efi_hii_config_alt(state,args);
	bool exporting=method==EFI_HII_CONFIG_EXPORT,routing=method==EFI_HII_CONFIG_ROUTE;
	if(!efi_hii_output(state,args[exporting?1:2],sizeof(uintn_t))||
		(!exporting&&!routing&&!efi_hii_output(state,args[3],sizeof(uintn_t))))return EFI_INVALID_PARAMETER;
	if(!exporting){
		efi_status status=efi_hii_config_progress(state,args[2],args[1],0);
		if(status!=EFI_SUCCESS||!args[1])return EFI_INVALID_PARAMETER;
	}
	config_routing_call*operation=zalloc(sizeof(*operation));
	if(!operation)return EFI_OUT_OF_RESOURCES;
	operation->method=method;
	memcpy(operation->args,args,(exporting?2:routing?3:4)*sizeof(uint64_t));
	efi_status status=efi_provider_call_bind(call,&operation_ops,operation);
	if(status!=EFI_SUCCESS){
		free(operation);
		return status;
	}
	if(!exporting){
		status=efi_hii_config_read(state,args[1],&operation->text,&operation->units);
		if(status!=EFI_SUCCESS||!operation->units)return status==EFI_SUCCESS?EFI_INVALID_PARAMETER:status;
	}
	operation->views=calloc(EFI_PROTOCOL_LIMIT,sizeof(*operation->views));
	if(!operation->views)return EFI_OUT_OF_RESOURCES;
	status=efi_protocol_views(state->domain,&access_guid,operation->views,EFI_PROTOCOL_LIMIT,&operation->count);
	if(status!=EFI_SUCCESS)return status;
	for(size_t i=1;i<operation->count;i++){
		efi_protocol_view view=operation->views[i];
		size_t at=i;
		while(at&&operation->views[at-1].sequence>view.sequence){
			operation->views[at]=operation->views[at-1];
			at--;
		}
		operation->views[at]=view;
	}
	if(exporting){
		status=efi_hii_config_variable_export(state,&operation->result,&operation->direct_count);
		if(status!=EFI_SUCCESS)return status;
		if(!operation->count&&!operation->direct_count)return EFI_NOT_FOUND;
	}
	status=efi_domain_allocate_owned(state->domain,efi_bs_data,1,VM_READ|VM_WRITE,&operation->outputs);
	if(status!=EFI_SUCCESS)return status;
	return advance_all(call,state,operation);
}
