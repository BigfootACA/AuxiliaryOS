/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../provider-private.h"
#include"../discovery.h"
#include<efi/protocols/tcg2.h>
#include<kernel/firmware/efi-protocol.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/task-api.h>
#include"../../../drivers/misc/tpm-tis.h"
#include<stdlib.h>

#define TCG2_METHOD_COUNT 7
#define TCG2_MAX_COMMAND 4096U
#define TCG2_VIEW_LIMIT 64U
#define TPM_CAP_PCRS 5U
#define TPM_CAP_PROPERTIES 6U

typedef struct tcg2_state{
	uintn_t backing;
	uintn_t stubs;
	uintn_t views[TCG2_VIEW_LIMIT];
	size_t view_count;
	uint64_t identity;
	bool published;
}tcg2_state;

static void tpm_changed(void){
	efi_provider_discovery_changed();
}

REGISTER_TPM_TIS_OBSERVER(tcg2,tpm_changed);

static void destroy(efi_domain*domain,void*data){
	tcg2_state*state=data;
	if(!state)return;
	if(state->published)
		efi_protocol_remove_handle(domain,state->backing);
	for(size_t index=0;index<state->view_count;index++)
		(void)efi_domain_free_owned(domain,state->views[index],1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

static efi_status copy_guest(efi_domain*domain,uintn_t address,void*buffer,size_t size,uint32_t access){
	if(!address||address>UINTN_MAX-size||!efi_provider_user_range(domain->mm,address,size,access))
		return EFI_INVALID_PARAMETER;
	return mm_copy_from_user(domain->mm,buffer,address,size)?EFI_INVALID_PARAMETER:EFI_SUCCESS;
}

static efi_status write_guest(efi_domain*domain,uintn_t address,const void*buffer,size_t size){
	if(!address||address>UINTN_MAX-size||!efi_provider_user_range(domain->mm,address,size,VM_WRITE))
		return EFI_INVALID_PARAMETER;
	return mm_copy_to_user(domain->mm,address,buffer,size)?EFI_INVALID_PARAMETER:EFI_SUCCESS;
}

static uint32_t get_be32(const uint8_t*buffer){
	return ((uint32_t)buffer[0]<<24)|((uint32_t)buffer[1]<<16)|
		((uint32_t)buffer[2]<<8)|buffer[3];
}

static int get_tpm_capability(file*tpm,uint32_t capability,uint32_t property,
	uint8_t*response,size_t*length){
	uint8_t command[]={0x80,0x01,0,0,0,22,0,0,0x01,0x7a,
		0,0,0,0,0,0,0,0,0,0,0,1};
	command[13]=(uint8_t)capability;
	command[14]=(uint8_t)(property>>24);
	command[15]=(uint8_t)(property>>16);
	command[16]=(uint8_t)(property>>8);
	command[17]=(uint8_t)property;
	size_t written=0;
	*length=0;
	if(file_write(tpm,command,sizeof(command),&written)||written!=sizeof(command)||
		file_read(tpm,response,TPM_TIS_MAX_BUFFER,length))return EIO;
	if(*length<19||response[0]!=0x80||response[1]!=1||
		get_be32(response+2)!=*length||get_be32(response+6)||response[10]>1||
		get_be32(response+11)!=capability)return EIO;
	return 0;
}

static int get_tpm_property(file*tpm,uint32_t property,uint8_t*response,uint32_t*value){
	size_t length;
	if(get_tpm_capability(tpm,TPM_CAP_PROPERTIES,property,response,&length)||length!=27||
		get_be32(response+15)!=1||get_be32(response+19)!=property)return EIO;
	*value=get_be32(response+23);
	return 0;
}

static int get_tpm_banks(file*tpm,uint8_t*response,uint32_t*supported,uint32_t*active){
	size_t length;
	if(get_tpm_capability(tpm,TPM_CAP_PCRS,0,response,&length)||response[10])return EIO;
	uint32_t count=get_be32(response+15);
	if(count>16)return EIO;
	*supported=*active=0;
	size_t offset=19;
	for(uint32_t index=0;index<count;index++){
		if(offset+3>length||response[offset+2]>length-offset-3)return EIO;
		uint32_t bit=0;
		if(!response[offset])switch(response[offset+1]){
			case 0x04:bit=1;break;
			case 0x0b:bit=2;break;
			case 0x0c:bit=4;break;
			case 0x0d:bit=8;break;
		}
		if(bit){
			if(*supported&bit)return EIO;
			*supported|=bit;
			for(unsigned byte=0;byte<response[offset+2];byte++)
				if(response[offset+3+byte])*active|=bit;
		}
		offset+=3+response[offset+2];
	}
	return offset==length&&*supported?0:EIO;
}

static efi_status capability(efi_domain*domain,file*tpm,const uint64_t*args){
	efi_tcg2_capability value={
		.size=sizeof(value),.structure_version={1,1},.protocol_version={1,1},
		.supported_event_logs=0,.tpm_present=true,
	};
	uint8_t size;
	if(copy_guest(domain,args[1],&size,sizeof(size),VM_READ)!=EFI_SUCCESS)return EFI_INVALID_PARAMETER;
	if(size<offsetof(efi_tcg2_capability,number_of_pcr_banks)){
		uint8_t required=sizeof(value);
		if(write_guest(domain,args[1],&required,sizeof(required))!=EFI_SUCCESS)return EFI_INVALID_PARAMETER;
		return EFI_BUFFER_TOO_SMALL;
	}
	uint8_t*response=malloc(TPM_TIS_MAX_BUFFER);
	if(!response)return EFI_OUT_OF_RESOURCES;
	uint32_t manufacturer=0,max_command=0,max_response=0,supported=0,active=0;
	int error=get_tpm_property(tpm,0x105,response,&manufacturer)||
		get_tpm_property(tpm,0x11e,response,&max_command)||
		get_tpm_property(tpm,0x11f,response,&max_response)||
		get_tpm_banks(tpm,response,&supported,&active);
	free(response);
	if(error||max_command<10||max_response<10)return EFI_DEVICE_ERROR;
	value.manufacturer_id=manufacturer;
	value.max_command_size=MIN(max_command,TPM_TIS_MAX_BUFFER);
	value.max_response_size=MIN(max_response,TPM_TIS_MAX_BUFFER);
	value.hash_algorithm_bitmap=supported;
	value.active_pcr_banks=active;
	value.number_of_pcr_banks=(uint32_t)__builtin_popcount(supported);
	if(size<sizeof(value)){
		value.size=offsetof(efi_tcg2_capability,number_of_pcr_banks);
		value.structure_version=(efi_tcg2_version){1,0};
		value.protocol_version=(efi_tcg2_version){1,0};
		return write_guest(domain,args[1],&value,value.size);
	}
	if(size>sizeof(value))size=sizeof(value);
	value.size=size;
	return write_guest(domain,args[1],&value,size);
}

static efi_status submit(efi_domain*domain,file*tpm,const uint64_t*args){
	uint8_t*input=NULL,*output=NULL;
	efi_status status=EFI_SUCCESS;
	size_t written=0,read=0;
	if(!args[1]||args[1]>TCG2_MAX_COMMAND||args[2]>UINTN_MAX-args[1]||
		!args[3]||args[3]>TPM_TIS_MAX_BUFFER||!args[4]||args[4]>UINTN_MAX-args[3]||
		!efi_provider_user_range(domain->mm,args[4],args[3],VM_WRITE))return EFI_INVALID_PARAMETER;
	input=malloc(args[1]);output=malloc(TPM_TIS_MAX_BUFFER);
	if(!input||!output){status=EFI_OUT_OF_RESOURCES;goto out;}
	status=copy_guest(domain,args[2],input,args[1],VM_READ);
	if(status!=EFI_SUCCESS)goto out;
	if(file_write(tpm,input,args[1],&written)||written!=args[1]){
		status=EFI_DEVICE_ERROR;
		goto out;
	}
	if(file_read(tpm,output,TPM_TIS_MAX_BUFFER,&read)||read<10||get_be32(output+2)!=read){
		status=EFI_DEVICE_ERROR;
		goto out;
	}
	if(read>args[3]){status=EFI_BUFFER_TOO_SMALL;goto out;}
	status=write_guest(domain,args[4],output,read);
out:
	free(input);free(output);
	return status;
}

static efi_status active_banks(efi_domain*domain,file*tpm,const uint64_t*args){
	if(!args[1]||args[1]>UINTN_MAX-sizeof(uint32_t)||
		!efi_provider_user_range(domain->mm,args[1],sizeof(uint32_t),VM_WRITE))
		return EFI_INVALID_PARAMETER;
	uint8_t*response=malloc(TPM_TIS_MAX_BUFFER);
	if(!response)return EFI_OUT_OF_RESOURCES;
	uint32_t supported=0,active=0;
	int error=get_tpm_banks(tpm,response,&supported,&active);
	free(response);
	if(error)return EFI_DEVICE_ERROR;
	active&=supported;
	return write_guest(domain,args[1],&active,sizeof(active));
}

static efi_status set_banks(file*tpm,const uint64_t*args){
	uint32_t requested=(uint32_t)args[1];
	if(!requested)return EFI_INVALID_PARAMETER;
	uint8_t*response=malloc(TPM_TIS_MAX_BUFFER);
	if(!response)return EFI_OUT_OF_RESOURCES;
	uint32_t supported=0,active=0;
	int error=get_tpm_banks(tpm,response,&supported,&active);
	free(response);
	if(error)return EFI_DEVICE_ERROR;
	if(requested&~supported)return EFI_INVALID_PARAMETER;
	return EFI_UNSUPPORTED;
}

static efi_status authorize_tpm(tcg2_state*state,file**opened){
	if(!task_current())return EFI_ACCESS_DENIED;
	int error=file_open(NULL,opened,"/dev/tpm0",FILE_READ|FILE_WRITE);
	if(error)return error==EACCES||error==EPERM?EFI_ACCESS_DENIED:EFI_DEVICE_ERROR;
	if(tpm_tis_file_identity(*opened)==state->identity)return EFI_SUCCESS;
	(void)file_close(*opened);
	*opened=NULL;
	return EFI_ACCESS_DENIED;
}

static efi_status invoke(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	tcg2_state*state=data;
	if(!state||!state->published||!args||args[0]!=state->backing)return EFI_INVALID_PARAMETER;
	if(method==1)return EFI_INVALID_PARAMETER;
	if(method==0||method==3||method==4||method==5){
		file*tpm=NULL;
		efi_status status=authorize_tpm(state,&tpm);
		if(status!=EFI_SUCCESS)return status;
		if(method==0)status=capability(domain,tpm,args);
		else if(method==3)status=submit(domain,tpm,args);
		else if(method==4)status=active_banks(domain,tpm,args);
		else status=set_banks(tpm,args);
		(void)file_close(tpm);
		return status;
	}
	return EFI_UNSUPPORTED;
}

static int create(efi_domain*domain,void**output){
	tcg2_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	*output=state;
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_TCG2,TCG2_METHOD_COUNT,&state->stubs);
	if(status!=EFI_SUCCESS)goto fail;
	return 0;
fail:
	destroy(domain,state);
	*output=NULL;
	return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
}

static int refresh(efi_domain*domain,void*data,efi_provider_refresh_kind kind){
	(void)kind;
	tcg2_state*state=data;
	if(!efi_provider_discovery_current(domain)){
		efi_provider_discovery_schedule(domain);
		return 0;
	}
	file*tpm=NULL;
	int result=file_open(NULL,&tpm,"/dev/tpm0",FILE_READ|FILE_WRITE);
	if(result&&result!=ENOENT&&result!=ENODEV&&result!=ENXIO)return result;
	uint64_t identity=result?0:tpm_tis_file_identity(tpm);
	if(tpm)(void)file_close(tpm);
	if(state->published&&state->identity==identity)return 0;
	if(state->published){
		efi_protocol_remove_handle(domain,state->backing);
		state->published=false;
		state->identity=0;
		state->backing=0;
	}
	if(!identity)return 0;
	if(state->view_count==ARRAY_SIZE(state->views))return ENOSPC;
	uintn_t backing=0;
	efi_status status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&backing);
	if(status!=EFI_SUCCESS)return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
	efi_tcg2_protocol protocol={0};
	for(unsigned method=0;method<TCG2_METHOD_COUNT;method++)
		((uintn_t*)&protocol)[method]=state->stubs+method*EFI_PROVIDER_STUB_SIZE;
	if(mm_copy_to_user(domain->mm,backing,&protocol,sizeof(protocol))){
		(void)efi_domain_free_owned(domain,backing,1);
		return EIO;
	}
	efi_protocol_binding binding={gEfiTcg2ProtocolGuid,backing};
	uintn_t handle=backing;
	status=efi_protocol_install_many(domain,&handle,&binding,1,false,false,NULL,NULL);
	if(status!=EFI_SUCCESS){
		(void)efi_domain_free_owned(domain,backing,1);
		return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
	}
	state->backing=backing;
	state->views[state->view_count++]=backing;
	state->identity=identity;
	state->published=true;
	return 0;
}

static unsigned argument_count(unsigned method){
	static const uint8_t counts[TCG2_METHOD_COUNT]={2,5,5,5,2,2,3};
	return method<ARRAY_SIZE(counts)?counts[method]:0;
}

static const efi_provider_ops tcg2_provider={
	.type=EFI_PROVIDER_TCG2,.create=create,.refresh=refresh,.destroy=destroy,
	.argument_count=argument_count,.invoke=invoke,
};

REGISTER_EFI_PROVIDER(tcg2_provider);
