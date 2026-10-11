/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"firmware-private.h"

void efi_dxe_dependency_free(efi_dxe_dependency*dependency){
	if(!dependency)return;
	free(dependency->bytes);
	memzero(dependency,sizeof(*dependency));
}

static efi_status dependency_validate(efi_dxe_dependency*dependency){
	const uint8_t*bytes=dependency->bytes;
	size_t size=dependency->size;
	if(bytes[0]==EFI_DEP_BEFORE||bytes[0]==EFI_DEP_AFTER){
		if(size!=sizeof(efi_guid)+2||bytes[size-1]!=EFI_DEP_END)return EFI_INVALID_PARAMETER;
		dependency->kind=bytes[0]==EFI_DEP_BEFORE?EFI_DEPENDENCY_BEFORE:EFI_DEPENDENCY_AFTER;
		memcpy(&dependency->target,bytes+1,sizeof(dependency->target));
		return EFI_SUCCESS;
	}
	size_t top=0,peak=0;
	dependency->requested=bytes[0]==EFI_DEP_SOR;
	for(size_t at=dependency->requested?1:0;at<size;){
		efi_dependency_opcode opcode=bytes[at++];
		switch(opcode){
			case EFI_DEP_PUSH:
				if(size-at<sizeof(efi_guid))return EFI_INVALID_PARAMETER;
				at+=sizeof(efi_guid);
				top++;
				break;
			case EFI_DEP_TRUE:case EFI_DEP_FALSE:top++;break;
			case EFI_DEP_AND:case EFI_DEP_OR:
				if(top<2)return EFI_INVALID_PARAMETER;
				top--;
				break;
			case EFI_DEP_NOT:
				if(!top)return EFI_INVALID_PARAMETER;
				break;
			case EFI_DEP_END:
				if(top!=1||at!=size)return EFI_INVALID_PARAMETER;
				dependency->stack=peak;
				return EFI_SUCCESS;
			default:return EFI_INVALID_PARAMETER;
		}
		if(top>EFI_DEP_STACK_LIMIT)return EFI_OUT_OF_RESOURCES;
		peak=MAX(peak,top);
	}
	return EFI_INVALID_PARAMETER;
}

efi_status efi_dxe_dependency_create(const void*bytes,size_t size,efi_dxe_dependency*dependency){
	if(!dependency)return EFI_INVALID_PARAMETER;
	memzero(dependency,sizeof(*dependency));
	/* No DEPEX is a separate architectural-protocol barrier, never TRUE here. */
	if(!bytes||!size)return EFI_INVALID_PARAMETER;
	if(size>EFI_DEP_BYTES_LIMIT)return EFI_OUT_OF_RESOURCES;
	dependency->bytes=malloc(size);
	if(!dependency->bytes)return EFI_OUT_OF_RESOURCES;
	memcpy(dependency->bytes,bytes,size);
	dependency->size=size;
	efi_status status=dependency_validate(dependency);
	if(status!=EFI_SUCCESS)efi_dxe_dependency_free(dependency);
	return status;
}

efi_status efi_dxe_dependency_evaluate(
	const efi_dxe_dependency*dependency,efi_dependency_lookup lookup,void*context,bool scheduled,bool*ready
){
	if(!dependency||!ready||!dependency->bytes||!dependency->size)return EFI_INVALID_PARAMETER;
	/* BEFORE/AFTER are ordering constraints handled by the dispatch queue. */
	if(dependency->kind!=EFI_DEPENDENCY_BOOLEAN)return EFI_UNSUPPORTED;
	if(dependency->requested&&!scheduled){
		*ready=false;
		return EFI_SUCCESS;
	}
	if(!dependency->stack||dependency->stack>EFI_DEP_STACK_LIMIT)return EFI_INVALID_PARAMETER;
	bool*stack=calloc(dependency->stack,sizeof(*stack));
	if(!stack)return EFI_OUT_OF_RESOURCES;
	size_t top=0;
	efi_status status=EFI_SUCCESS;
	for(size_t at=dependency->requested?1:0;at<dependency->size;){
		efi_dependency_opcode opcode=dependency->bytes[at++];
		bool value;
		switch(opcode){
			case EFI_DEP_PUSH:{
				if(!lookup){
					status=EFI_UNSUPPORTED;
					goto done;
				}
				efi_guid guid;
				memcpy(&guid,dependency->bytes+at,sizeof(guid));
				at+=sizeof(guid);
				status=lookup(context,&guid,&value);
				if(status!=EFI_SUCCESS)goto done;
				stack[top++]=value;
				break;
			}
			case EFI_DEP_TRUE:case EFI_DEP_FALSE:stack[top++]=opcode==EFI_DEP_TRUE;break;
			case EFI_DEP_NOT:stack[top-1]=!stack[top-1];break;
			case EFI_DEP_AND:case EFI_DEP_OR:
				value=stack[--top];
				stack[top-1]=opcode==EFI_DEP_AND?stack[top-1]&&value:stack[top-1]||value;
				break;
			case EFI_DEP_END:
				*ready=stack[0];
				goto done;
			default:
				status=EFI_INVALID_PARAMETER;
				goto done;
		}
	}
done:
	free(stack);
	return status;
}
