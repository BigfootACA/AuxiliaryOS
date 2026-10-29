/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"dxe-private.h"

/* A real position-independent ARM64 boot-service image supplies the firmware
 * owner's LoadedImage identity without depending on a build-host GenFw tool.
 * Its entry returns EFI_SUCCESS; firmware services execute through stubs. */
typedef struct dxe_core_file{
	uint8_t dos[64];
	pe_file_header nt;
	pe_opt_header_common common;
	pe_opt_header_pe64 optional;
	pe_section_header section;
	uint8_t padding[512-64-sizeof(pe_file_header)-sizeof(pe_opt_header_common)-sizeof(pe_opt_header_pe64)-sizeof(pe_section_header)];
	uint32_t code[128];
}cdecl_attr_packed dxe_core_file;

static const dxe_core_file core_file={
	.dos={[0]='M',[1]='Z',[60]=64},
	.nt={
		.magic={.u32=PE_MAGIC},
		.machine=MACHINE_ARM64,
		.sections_cnt=1,
		.opt_hdr_size=sizeof(pe_opt_header_common)+sizeof(pe_opt_header_pe64),
		.flags=PE_FLAG_EXECUTABLE_IMAGE|PE_FLAG_LARGE_ADDRESS_AWARE|PE_FLAG_DLL,
	},
	.common={.magic=PE64_MAGIC,.code_size=512,.entrypoint=4096,.code_base=4096},
	.optional={
		.section_align=4096,
		.file_align=512,
		.image_size=8192,
		.headers_size=512,
		.subsystem=SUBSYS_EFI_BS_DXE,
		.stack_reserve_size=128*1024,
		.stack_commit_size=4096,
		.data_dir_size=16,
	},
	.section={
		.name=".text",
		.misc={.virtual_size=8},
		.virtual_address=4096,
		.raw_data_size=512,
		.raw_data_ptr=512,
		.flags=PE_SCN_CNT_CODE|PE_SCN_MEM_READ|PE_SCN_MEM_EXECUTE,
	},
	.code={UINT32_C(0xd2800000),UINT32_C(0xd65f03c0)},
};

static_assert(sizeof(core_file)==1024,"firmware core PE file layout");

typedef struct dxe_core_operation{
	unsigned method;
	uint64_t args[7];
	uintn_t output;
	efi_image_record*image;
	efi_image_record*producer;
}dxe_core_operation;

static void release(efi_domain*domain,void*data,void*context){
	efi_dxe_state*state=data;
	dxe_core_operation*operation=context;
	state->initializing=false;
	if(operation->image){
		if(operation->image->state!=EFI_IMAGE_RUNNING)efi_image_detach(operation->image);
		efi_image_unref(operation->image);
	}
	efi_image_call_put(operation->producer);
	if(operation->output)(void)efi_domain_free_owned(domain,operation->output,1);
	free(operation);
}

static efi_status resume(efi_provider_call*call,void*data,void*context,efi_status status){
	efi_dxe_state*state=data;
	dxe_core_operation*operation=context;
	if(status!=EFI_SUCCESS)return status;
	if(operation->image->state!=EFI_IMAGE_RESIDENT)return EFI_MEDIA_CHANGED;
	state->core=efi_image_callback_pin(operation->image);
	if(!state->core)return EFI_MEDIA_CHANGED;
	efi_image_unref(operation->image);
	operation->image=NULL;
	unsigned method=operation->method;
	uint64_t args[7];
	memcpy(args,operation->args,sizeof(args));
	status=efi_provider_call_unbind(call);
	if(status!=EFI_SUCCESS)return status;
	return efi_dxe_begin(call,state->domain,state,method,args);
}

static const efi_provider_continuation_ops core_ops={.resume=resume,.release=release};

efi_status efi_dxe_core_begin(efi_provider_call*call,efi_dxe_state*state,unsigned method,const uint64_t*args){
	if(state->initializing)return EFI_ALREADY_STARTED;
	dxe_core_operation*operation=zalloc(sizeof(*operation));
	if(!operation)return EFI_OUT_OF_RESOURCES;
	operation->method=method;
	unsigned count=efi_dxe_argument_count(method);
	if(count!=EFI_PROVIDER_NO_ARGUMENTS)memcpy(operation->args,args,count*sizeof(*args));
	state->initializing=true;
	efi_status status=efi_provider_call_bind(call,&core_ops,operation);
	if(status!=EFI_SUCCESS){
		release(state->domain,state,operation);
		return status;
	}
	status=efi_domain_allocate_owned(state->domain,efi_bs_data,1,VM_READ|VM_WRITE,&operation->output);
	if(status!=EFI_SUCCESS)return status;
	status=efi_image_load_bytes(state->domain,0,NULL,0,&core_file,sizeof(core_file),0,0,operation->output);
	if(status!=EFI_SUCCESS)return status;
	uintn_t handle=*(uintn_t*)mm_phys_to_virt(operation->output);
	operation->image=efi_image_find_get(state->domain,handle);
	if(!operation->image)return EFI_MEDIA_CHANGED;
	uintn_t function=state->domain->stubs+EFI_SVC_START_IMAGE*EFI_STUB_SIZE;
	efi_image_record*record=efi_provider_call_image_get(call,function);
	operation->producer=efi_image_callback_pin(record);
	if(!operation->producer){
		efi_image_unref(record);
		return EFI_ACCESS_DENIED;
	}
	uintn_t inputs[]={handle,0,0};
	status=efi_provider_call_upcall(call,record,function,inputs,ARRAY_SIZE(inputs));
	efi_image_unref(record);
	return status;
}
