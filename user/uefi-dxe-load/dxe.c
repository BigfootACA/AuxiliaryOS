/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"uefi-dxe-load.h"
#include<efi/efi_status.h>
#include<fcntl.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

static void set_error(char*error,size_t length,const char*text){
	if(!error||!length)return;
	snprintf(error,length,"%s",text);
}

static void set_error_errno(char*error,size_t length,const char*text,int saved){
	if(error&&length)snprintf(error,length,"%s: %s",text,strerror(saved));
}

static bool efi_path_valid(const char*path){
	const char*cursor;
	if(!path||strncmp(path,"/efi/",5)||!path[5])return false;
	for(cursor=path+5;*cursor;){
		const char*slash=strchr(cursor,'/');
		size_t length=slash?(size_t)(slash-cursor):strlen(cursor);
		if(!length||(length==1&&cursor[0]=='.')||
			(length==2&&cursor[0]=='.'&&cursor[1]=='.'))return false;
		if(!slash)break;
		cursor=slash+1;
		if(!*cursor)return false;
	}
	return true;
}

int uefi_dxe_open_path(const char*path){
	int directory=-1;
	const char*cursor;
	if(!efi_path_valid(path)){errno=EACCES;return -1;}
	directory=open("/efi",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(directory<0)return -1;
	cursor=path+5;
	for(;;){
		const char*slash=strchr(cursor,'/');
		size_t length=slash?(size_t)(slash-cursor):strlen(cursor);
		char component[UEFI_DXE_PATH_MAX];
		int next;
		if(!length||length>=sizeof(component)){
			errno=EACCES;
			close(directory);
			return -1;
		}
		memcpy(component,cursor,length);
		component[length]=0;
		if(!slash){
			next=openat(directory,component,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
			close(directory);
			return next;
		}
		next=openat(directory,component,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
		if(next<0){
			int saved=errno;
			close(directory);
			errno=saved;
			return -1;
		}
		close(directory);
		directory=next;
		cursor=slash+1;
	}
}

void uefi_dxe_config_init(uefi_dxe_config*config){
	if(!config)return;
	memset(config,0,sizeof(*config));
	config->image_fd=-1;
	config->runtime=UEFI_DXE_DEFAULT_RUNTIME;
}

int uefi_dxe_set_path(
	uefi_dxe_config*config,const char*path,char*error,size_t length
){
	size_t count;
	if(!config||!path){
		errno=EINVAL;
		set_error(error,length,"No configuration or file name");
		return -1;
	}
	count=strnlen(path,sizeof(config->path));
	if(count>=sizeof(config->path)){
		errno=ENAMETOOLONG;
		set_error(error,length,"The file path is too long");
		return -1;
	}
	if(!path[0]||!efi_path_valid(path)){
		errno=EINVAL;
		set_error(error,length,"EFI images must be under /efi");
		return -1;
	}
	memcpy(config->path,path,count+1U);
	return 0;
}

int uefi_dxe_set_fd(uefi_dxe_config*config,int fd,char*error,size_t length){
	if(!config||fd<0||fcntl(fd,F_GETFD)<0){
		errno=EBADF;
		set_error(error,length,"No EFI image descriptor");
		return -1;
	}
	config->image_fd=fd;
	config->has_image_fd=true;
	config->path[0]=0;
	return 0;
}

int uefi_dxe_set_runtime(
	uefi_dxe_config*config,uint64_t id,uint64_t generation,
	char*error,size_t length
){
	if(!config){
		errno=EINVAL;
		set_error(error,length,"No configuration");
		return -1;
	}
	if(!id){
		errno=EINVAL;
		set_error(error,length,"Choose a runtime to load into");
		return -1;
	}
	config->runtime=id;
	config->generation=generation;
	return 0;
}

int uefi_dxe_add_argument(
	uefi_dxe_config*config,const char*argument,char*error,size_t length
){
	size_t count;
	if(!config||!argument){
		errno=EINVAL;
		set_error(error,length,"No configuration or argument");
		return -1;
	}
	count=strlen(argument)+1U;
	if(count>sizeof(config->arguments)-config->arguments_size){
		errno=E2BIG;
		set_error(error,length,"The load options are too large");
		return -1;
	}
	memcpy(config->arguments+config->arguments_size,argument,count);
	config->arguments_size+=(uint32_t)count;
	return 0;
}

int uefi_dxe_validate(const uefi_dxe_config*config,char*error,size_t length){
	if(!config){
		errno=EINVAL;
		set_error(error,length,"No configuration");
		return -1;
	}
	if(config->has_image_fd){
		if(config->image_fd<0||fcntl(config->image_fd,F_GETFD)<0){
			errno=EBADF;
			set_error(error,length,"The EFI image descriptor is invalid");
			return -1;
		}
	}else if(strnlen(config->path,sizeof(config->path))>=sizeof(config->path)){
		errno=ENAMETOOLONG;
		set_error(error,length,"The file path is not terminated");
		return -1;
	}
	if(!config->has_image_fd&&(!config->path[0]||!efi_path_valid(config->path))){
		errno=EINVAL;
		set_error(error,length,"EFI images must be under /efi");
		return -1;
	}
	if(!config->runtime){
		errno=EINVAL;
		set_error(error,length,"Choose a runtime to load into");
		return -1;
	}
	if(config->arguments_size>sizeof(config->arguments)){
		errno=EINVAL;
		set_error(error,length,"The load options are malformed");
		return -1;
	}
	return 0;
}

struct uefi_dxe_status_name{
	uint64_t status;
	const char*name;
};

static const struct uefi_dxe_status_name status_names[]={
	{EFI_SUCCESS,"SUCCESS"},
	{EFI_LOAD_ERROR,"LOAD_ERROR"},
	{EFI_INVALID_PARAMETER,"INVALID_PARAMETER"},
	{EFI_UNSUPPORTED,"UNSUPPORTED"},
	{EFI_BAD_BUFFER_SIZE,"BAD_BUFFER_SIZE"},
	{EFI_BUFFER_TOO_SMALL,"BUFFER_TOO_SMALL"},
	{EFI_NOT_READY,"NOT_READY"},
	{EFI_DEVICE_ERROR,"DEVICE_ERROR"},
	{EFI_WRITE_PROTECTED,"WRITE_PROTECTED"},
	{EFI_OUT_OF_RESOURCES,"OUT_OF_RESOURCES"},
	{EFI_VOLUME_CORRUPTED,"VOLUME_CORRUPTED"},
	{EFI_VOLUME_FULL,"VOLUME_FULL"},
	{EFI_NO_MEDIA,"NO_MEDIA"},
	{EFI_MEDIA_CHANGED,"MEDIA_CHANGED"},
	{EFI_NOT_FOUND,"NOT_FOUND"},
	{EFI_ACCESS_DENIED,"ACCESS_DENIED"},
	{EFI_NO_RESPONSE,"NO_RESPONSE"},
	{EFI_NO_MAPPING,"NO_MAPPING"},
	{EFI_TIMEOUT,"TIMEOUT"},
	{EFI_NOT_STARTED,"NOT_STARTED"},
	{EFI_ALREADY_STARTED,"ALREADY_STARTED"},
	{EFI_ABORTED,"ABORTED"},
	{EFI_ICMP_ERROR,"ICMP_ERROR"},
	{EFI_TFTP_ERROR,"TFTP_ERROR"},
	{EFI_PROTOCOL_ERROR,"PROTOCOL_ERROR"},
	{EFI_INCOMPATIBLE_VERSION,"INCOMPATIBLE_VERSION"},
	{EFI_SECURITY_VIOLATION,"SECURITY_VIOLATION"},
	{EFI_CRC_ERROR,"CRC_ERROR"},
	{EFI_END_OF_MEDIA,"END_OF_MEDIA"},
	{EFI_END_OF_FILE,"END_OF_FILE"},
	{EFI_INVALID_LANGUAGE,"INVALID_LANGUAGE"},
	{EFI_COMPROMISED_DATA,"COMPROMISED_DATA"},
	{EFI_HTTP_ERROR,"HTTP_ERROR"},
	{EFI_NETWORK_UNREACHABLE,"NETWORK_UNREACHABLE"},
	{EFI_HOST_UNREACHABLE,"HOST_UNREACHABLE"},
	{EFI_PROTOCOL_UNREACHABLE,"PROTOCOL_UNREACHABLE"},
	{EFI_PORT_UNREACHABLE,"PORT_UNREACHABLE"},
	{EFI_CONNECTION_FIN,"CONNECTION_FIN"},
	{EFI_CONNECTION_RESET,"CONNECTION_RESET"},
	{EFI_CONNECTION_REFUSED,"CONNECTION_REFUSED"},
	{EFI_WARN_UNKNOWN_GLYPH,"WARN_UNKNOWN_GLYPH"},
	{EFI_WARN_DELETE_FAILURE,"WARN_DELETE_FAILURE"},
	{EFI_WARN_WRITE_FAILURE,"WARN_WRITE_FAILURE"},
	{EFI_WARN_BUFFER_TOO_SMALL,"WARN_BUFFER_TOO_SMALL"},
	{EFI_WARN_STALE_DATA,"WARN_STALE_DATA"},
	{EFI_WARN_FILE_SYSTEM,"WARN_FILE_SYSTEM"},
};

const char* uefi_dxe_status_name(uint64_t status){
	for(size_t index=0;index<sizeof(status_names)/sizeof(*status_names);index++)
		if(status_names[index].status==status)return status_names[index].name;
	return NULL;
}

void uefi_dxe_format_result(const uefi_dxe_result*result,char*out,size_t length){
	const char*name;
	char exit_text[UEFI_DXE_RESULT_MAX];
	const char*exit_value="(none)";
	if(!out||!length)return;
	*out=0;
	if(!result)return;
	if(result->exit_data_size>=sizeof(uint16_t)){
		size_t at=0;
		while(at+1U<result->exit_data_size&&at+1U<sizeof(exit_text)){
			uint16_t unit;
			memcpy(&unit,result->exit_data+at,sizeof(unit));
			if(!unit)break;
			exit_text[at/2U]=unit>=0x80?'?':(char)unit;
			at+=sizeof(unit);
		}
		exit_text[at/2U]=0;
		exit_value=exit_text;
	}else if(result->exit_data[0])exit_value=result->exit_data;
	name=uefi_dxe_status_name(result->status);
	if(!result->status_valid)
		snprintf(out,length,"no EFI_STATUS, exit code %d, ExitData=%s",
			result->exit_code,exit_value);
	else if(name)snprintf(out,length,"EFI_STATUS=%s (0x%016llx), exit code %d, ExitData=%s",
		name,(unsigned long long)result->status,result->exit_code,
		exit_value);
	else snprintf(out,length,"EFI_STATUS=0x%016llx, exit code %d, ExitData=%s",
		(unsigned long long)result->status,result->exit_code,
		exit_value);
}

static const char*execution_text(uint32_t execution){
	switch(execution){
		case AUX_EFI_EXECUTION_AUTO:return "auto";
		case AUX_EFI_EXECUTION_EL0:return "el0";
		case AUX_EFI_EXECUTION_EL1:return "el1";
		case AUX_EFI_EXECUTION_NATIVE:return "native";
		default:return "unknown";
	}
}

static const char*state_text(uint32_t state){
	switch(state){
		case AUX_EFI_DOMAIN_LIVE:return "live";
		case AUX_EFI_DOMAIN_DYING:return "dying";
		case AUX_EFI_DOMAIN_DEAD:return "dead";
		default:return "unknown";
	}
}

void uefi_dxe_format_runtime(const aux_efi_domain_info*info,char*out,size_t length){
	if(!out||!length)return;
	*out=0;
	if(!info)return;
	snprintf(out,length,"%s, %s, %llu/%llu pages free",
		execution_text(info->execution),state_text(info->state),
		(unsigned long long)info->free_pages,(unsigned long long)info->pages);
}

int uefi_dxe_scan(
	int bus,aux_efi_domain_info*infos,size_t capacity,size_t*count,
	char*error,size_t length
){
	aux_efi_list_request*request;
	int saved;
	if(!infos||!capacity||capacity>UEFI_DXE_RUNTIMES_MAX||!count){
		errno=EINVAL;
		set_error(error,length,"No room for the runtime list");
		return -1;
	}
	if(!(request=calloc(1,sizeof(*request)))){
		set_error_errno(error,length,"List runtimes failed",errno);
		return -1;
	}
	request->capacity=(uint32_t)capacity;
	if(aux_efi_list(bus,request)<0){
		saved=errno;
		set_error_errno(error,length,"List runtimes failed",saved);
		errno=saved;
		free(request);
		return -1;
	}
	memcpy(infos,request->domains,request->count*sizeof(*infos));
	*count=request->count;
	free(request);
	return 0;
}

int uefi_dxe_load(
	int bus,const uefi_dxe_config*config,uefi_dxe_result*result,
	char*error,size_t length
){
	aux_efi_run_request*request;
	int saved;
	if(!result){
		errno=EINVAL;
		set_error(error,length,"No result buffer");
		return -1;
	}
	memset(result,0,sizeof(*result));
	if(uefi_dxe_validate(config,error,length)<0)return -1;
	{
		int image=config->has_image_fd?dup(config->image_fd):uefi_dxe_open_path(config->path);
		if(image<0){
			saved=errno;
			set_error_errno(error,length,"Cannot open the EFI image",saved);
			errno=saved;
			return -1;
		}
		uint8_t header[64];
		// a duplicated descriptor shares its offset with the caller's
		ssize_t got=pread(image,header,sizeof(header),0);
		if(got<0||(size_t)got<sizeof(header)||
		   (header[0]!='M'||header[1]!='Z')){
			close(image);
			errno=ENOEXEC;
			set_error(error,length,"Not a PE/COFF EFI image");
			return -1;
		}
		uint32_t pe_offset;
		memcpy(&pe_offset,header+60,sizeof(pe_offset));
		uint8_t pe_header[8];
		got=pread(image,pe_header,sizeof(pe_header),pe_offset);
		close(image);
		if(got!=(ssize_t)sizeof(pe_header)||memcmp(pe_header,"PE\0\0",4)){
			errno=ENOEXEC;
			set_error(error,length,"Not a PE/COFF EFI image");
			return -1;
		}
		uint16_t machine;
		memcpy(&machine,pe_header+4,sizeof(machine));
		if(machine!=0xaa64){
			errno=ENOEXEC;
			set_error(error,length,"EFI image architecture does not match this platform");
			return -1;
		}
	}
	if(!(request=calloc(1,sizeof(*request)))){
		set_error_errno(error,length,"Load failed",errno);
		return -1;
	}
	request->id=config->runtime;
	request->generation=config->generation;
	if(config->has_image_fd){
		request->image_fd=dup(config->image_fd);
		if(request->image_fd<0){
			saved=errno;
			set_error_errno(error,length,"Load failed",saved);
			errno=saved;
			free(request);
			return -1;
		}
		request->has_image=1;
	}else memcpy(request->path,config->path,sizeof(request->path));
	request->arguments_size=config->arguments_size;
	memcpy(request->arguments,config->arguments,config->arguments_size);
	if(aux_efi_run(bus,request)<0){
		saved=errno;
		if(request->has_image)close(request->image_fd);
		set_error_errno(error,length,"Load failed",saved);
		errno=saved;
		free(request);
		return -1;
	}
	if(request->has_image)close(request->image_fd);
	result->runtime=request->id;
	result->generation=request->generation;
	result->status=request->status;
	result->exit_code=request->exit_code;
	result->status_valid=request->status_valid;
	result->exit_data_size=request->exit_data_size;
	if(request->exit_data_size)memcpy(result->exit_data,request->exit_data,request->exit_data_size);
	free(request);
	return 0;
}

int uefi_dxe_unload(int bus,uint64_t id,uint64_t generation,char*error,size_t length){
	aux_efi_domain_request request={.id=id,.generation=generation};
	int saved;
	if(!id){
		errno=EINVAL;
		set_error(error,length,"Choose a runtime to unload");
		return -1;
	}
	if(aux_efi_terminate(bus,&request)<0){
		saved=errno;
		set_error_errno(error,length,"Unload failed",saved);
		errno=saved;
		return -1;
	}
	return 0;
}
