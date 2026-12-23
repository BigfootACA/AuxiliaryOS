/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<aux/efi.h>
#include<ipcbus.h>
#include<errno.h>
#include<string.h>
#include<fcntl.h>
#include<unistd.h>

static void write_integer(ipcbus_writer*w,const char*key,uint64_t value){
	ipcbus_write_key(w,key);
	ipcbus_write_int(w,(int64_t)value);
}

static bool read_integer(ipcbus_view value,const char*key,uint64_t*out){
	int64_t number;
	if(!ipcbus_view_int(ipcbus_view_get(value,key),&number))return false;
	*out=(uint64_t)number;
	return true;
}

static bool read_domain(ipcbus_view value,aux_efi_domain_info*info){
	uint64_t state,execution,handoff;
	if(!read_integer(value,"id",&info->id)||!read_integer(value,"generation",&info->generation)||
		!read_integer(value,"physical_start",&info->physical_start)||!read_integer(value,"pages",&info->pages)||
		!read_integer(value,"free_pages",&info->free_pages)||!read_integer(value,"memory_generation",&info->memory_generation)||
		!read_integer(value,"state",&state)||!read_integer(value,"execution",&execution)||
		!read_integer(value,"handoff",&handoff)||handoff>AUX_EFI_HANDOFF_VM||
		state>AUX_EFI_DOMAIN_DEAD||execution>AUX_EFI_EXECUTION_NATIVE)return false;
	info->state=(uint32_t)state;
	info->execution=(uint32_t)execution;
	info->handoff=(uint32_t)handoff;
	return true;
}

static int call(int bus,const char*method,ipcbus_writer*w,ipcbus_result*result){
	int r=ipcbus_call_method_writer(bus,AUX_EFI_BUS_PATH,method,w,result);
	ipcbus_writer_fini(w);
	if(r<0)return -1;
	if(result->status){
		int error=result->status<0?-result->status:EPROTO;
		ipcbus_result_release(bus,result);
		errno=error;
		return -1;
	}
	return 0;
}

static int domain_action(int bus,const char*method,aux_efi_domain_request*request){
	ipcbus_writer w;
	ipcbus_result result={0};
	if(!request){errno=EINVAL;return -1;}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	write_integer(&w,"id",request->id);
	write_integer(&w,"generation",request->generation);
	if(!strcmp(method,"Create")){
		write_integer(&w,"execution",request->execution);
		write_integer(&w,"handoff",request->handoff);
		write_integer(&w,"timeout_ms",request->timeout_ms);
		write_integer(&w,"reserve_order",request->reserve_order);
		if(request->boot_disk[0]){
			ipcbus_write_key(&w,"boot_disk");
			ipcbus_write_string(&w,request->boot_disk);
		}
	}
	ipcbus_write_map_end(&w);
	if(call(bus,method,&w,&result)<0)return -1;
	bool valid=read_domain(result.value,&request->info);
	ipcbus_result_release(bus,&result);
	if(!valid){errno=EPROTO;return -1;}
	request->id=request->info.id;
	request->generation=request->info.generation;
	return 0;
}

int aux_efi_create(int bus,aux_efi_domain_request*request){
	return domain_action(bus,"Create",request);
}

int aux_efi_destroy(int bus,aux_efi_domain_request*request){
	return domain_action(bus,"Destroy",request);
}

int aux_efi_terminate(int bus,aux_efi_domain_request*request){
	return domain_action(bus,"Terminate",request);
}

int aux_efi_list(int bus,aux_efi_list_request*request){
	ipcbus_result result={0};
	if(!request||!request->capacity||request->capacity>AUX_EFI_LIST_MAX){errno=EINVAL;return -1;}
	if(ipcbus_read_property(bus,AUX_EFI_BUS_PATH,"Runtimes",&result)<0)return -1;
	bool valid=ipcbus_view_type(result.value)==IPCBUS_TYPE_ARRAY;
	request->count=0;
	request->next=0;
	for(size_t i=0;valid&&i<ipcbus_view_count(result.value);i++){
		aux_efi_domain_info info;
		if(!(valid=read_domain(ipcbus_view_at(result.value,i),&info)))break;
		if(info.id<=request->cursor)continue;
		if(request->count==request->capacity){
			request->next=request->domains[request->count-1].id;
			break;
		}
		request->domains[request->count++]=info;
	}
	ipcbus_result_release(bus,&result);
	if(!valid){errno=EPROTO;return -1;}
	return 0;
}

int aux_efi_query(int bus,aux_efi_domain_request*request){
	ipcbus_result result={0};
	aux_efi_domain_info info;
	int error=ENOENT;
	if(!request){errno=EINVAL;return -1;}
	if(ipcbus_read_property(bus,AUX_EFI_BUS_PATH,"Runtimes",&result)<0)return -1;
	if(ipcbus_view_type(result.value)!=IPCBUS_TYPE_ARRAY){error=EPROTO;goto done;}
	for(size_t i=0;i<ipcbus_view_count(result.value);i++){
		if(!read_domain(ipcbus_view_at(result.value,i),&info)){error=EPROTO;break;}
		if(info.id!=(request->id?:1))continue;
		if(request->generation&&request->generation!=info.generation){error=ESTALE;break;}
		request->info=info;
		request->id=info.id;
		request->generation=info.generation;
		error=0;
		break;
	}
done:
	ipcbus_result_release(bus,&result);
	if(error){errno=error;return -1;}
	return 0;
}

int aux_efi_run_streams(int bus,aux_efi_run_request*request,const int streams[3]){
	ipcbus_writer w;
	ipcbus_result result={.timeout_ms=-1};
	size_t at=0,argc=0;
	const char*mode=NULL;
	if(!request||!streams||(!request->has_image&&(!request->path[0]||
		!memchr(request->path,0,sizeof(request->path))))||
		request->arguments_size>sizeof(request->arguments)){errno=EINVAL;return -1;}
	if(request->has_image&&fcntl(request->image_fd,F_GETFD)<0){errno=EBADF;return -1;}
	switch(request->dma_handoff){
		case AUX_EFI_DMA_HANDOFF_DEFAULT:break;
		case AUX_EFI_DMA_HANDOFF_IDENTITY:mode="identity";break;
		case AUX_EFI_DMA_HANDOFF_UNMAP:mode="unmap";break;
		default:errno=EINVAL;return -1;
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	write_integer(&w,"id",request->id);
	write_integer(&w,"generation",request->generation);
	if(request->has_image){
		ipcbus_write_key(&w,"image");
		ipcbus_write_fd(&w,request->image_fd);
	}else{
		ipcbus_write_key(&w,"path");
		ipcbus_write_string(&w,request->path);
	}
	if(mode){
		ipcbus_write_key(&w,"dma_handoff");
		ipcbus_write_string(&w,mode);
	}
	if(request->debug_yield){
		ipcbus_write_key(&w,"debug_yield");
		ipcbus_write_bool(&w,true);
	}
	if(request->reset_to_runner){
		ipcbus_write_key(&w,"reset_to_runner");
		ipcbus_write_bool(&w,true);
	}
	if(request->memory_map_limit)write_integer(&w,"memory_map_limit",request->memory_map_limit);
	ipcbus_write_key(&w,"stdio");
	ipcbus_write_array_begin(&w);
	for(int fd=0;fd<3;fd++){
		if(fcntl(streams[fd],F_GETFD)<0)ipcbus_write_null(&w);
		else ipcbus_write_fd(&w,streams[fd]);
	}
	ipcbus_write_array_end(&w);
	if(request->has_initrd){
		ipcbus_write_key(&w,"initrd");
		ipcbus_write_fd(&w,request->initrd_fd);
	}
	ipcbus_write_key(&w,"arguments");
	ipcbus_write_array_begin(&w);
	while(at<request->arguments_size){
		const char*argument=request->arguments+at;
		const char*end=memchr(argument,0,request->arguments_size-at);
		if(!end||++argc>63){ipcbus_writer_fini(&w);errno=EINVAL;return -1;}
		ipcbus_write_string(&w,argument);
		at=(size_t)(end-request->arguments)+1;
	}
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	if(call(bus,"Run",&w,&result)<0)return -1;
	uint64_t exit_code;
	uint64_t reset_type,reset_status,reset_data_size;
	bool status_valid;
	bool reset_requested;
	uint64_t exit_data_size;
	const void*exit_data;
	size_t exit_data_length;
	const void*reset_data;
	size_t reset_data_length;
	bool valid=read_integer(result.value,"id",&request->id)&&
		read_integer(result.value,"generation",&request->generation)&&
		read_integer(result.value,"status",&request->status)&&
		read_integer(result.value,"exit_code",&exit_code)&&
		ipcbus_view_bool(ipcbus_view_get(result.value,"status_valid"),&status_valid)&&
		read_integer(result.value,"exit_data_size",&exit_data_size)&&exit_data_size<=sizeof(request->exit_data)&&
		(exit_data=ipcbus_view_blob(ipcbus_view_get(result.value,"exit_data"),&exit_data_length))&&
		exit_data_length==exit_data_size&&
		ipcbus_view_bool(ipcbus_view_get(result.value,"reset_requested"),&reset_requested)&&
		read_integer(result.value,"reset_type",&reset_type)&&
		read_integer(result.value,"reset_status",&reset_status)&&
		read_integer(result.value,"reset_data_size",&reset_data_size)&&reset_data_size<=sizeof(request->reset_data)&&
		(reset_data=ipcbus_view_blob(ipcbus_view_get(result.value,"reset_data"),&reset_data_length))&&
		reset_data_length==reset_data_size;
	if(valid){
		request->exit_code=(int32_t)exit_code;
		request->status_valid=status_valid;
		request->exit_data_size=(uint32_t)exit_data_size;
		request->reset_requested=reset_requested;
		request->reset_type=(uint32_t)reset_type;
		request->reset_status=reset_status;
		request->reset_data_size=(uint32_t)reset_data_size;
	}
	if(valid&&exit_data_size)memcpy(request->exit_data,exit_data,(size_t)exit_data_size);
	if(valid&&reset_data_size)memcpy(request->reset_data,reset_data,(size_t)reset_data_size);
	ipcbus_result_release(bus,&result);
	if(!valid){errno=EPROTO;return -1;}
	return 0;
}

int aux_efi_run(int bus,aux_efi_run_request*request){
	const int streams[]={0,1,2};
	return aux_efi_run_streams(bus,request,streams);
}
