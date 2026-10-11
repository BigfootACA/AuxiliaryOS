/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"config-private.h"

uint8_t efi_hii_config_value_byte(const char16*text,const efi_hii_config_range*range,size_t index){
	size_t end=range->value+range->digits;
	if(index>=range->digits/2+range->digits%2)return 0;
	size_t at=end-index*2;
	unsigned low=efi_hii_config_hex(text[at-1]),high=0;
	if(at-range->value>1)high=efi_hii_config_hex(text[at-2]);
	return high*16+low;
}

efi_status efi_hii_config_range_encode(
	efi_hii_config_buffer*output,const char16*text,const efi_hii_config_range*range,const uint8_t*block,size_t size
){
	if(range->offset>size||range->width>size-range->offset)return EFI_DEVICE_ERROR;
	if(range->width>(EFI_HII_CONFIG_UNIT_LIMIT-output->units)/2)return EFI_OUT_OF_RESOURCES;
	efi_status status=efi_hii_config_append(output,text+range->start,range->end-range->start);
	if(status==EFI_SUCCESS)status=efi_hii_config_append(output,L"&VALUE=",7);
	static const char16 digits[]=L"0123456789abcdef";
	for(size_t i=range->width;status==EFI_SUCCESS&&i;i--){
		uint8_t byte=block[range->offset+i-1];
		char16 value[]={digits[byte>>4],digits[byte&15]};
		status=efi_hii_config_append(output,value,2);
	}
	return status;
}

efi_status efi_hii_config_block(efi_hii_database*state,unsigned method,const uint64_t*args){
	bool to_block=method==EFI_HII_CONFIG_TO_BLOCK;
	uintn_t progress=args[to_block?4:5];
	if(!efi_hii_output(state,progress,sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	efi_status status=efi_hii_config_progress(state,progress,args[1],0);
	if(status!=EFI_SUCCESS)return status;
	if(to_block){
		if(!efi_hii_output(state,args[3],sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	}else if(!args[2]||!efi_hii_output(state,args[4],sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	char16*text=NULL;
	size_t units=0,start=0,error=0;
	status=efi_hii_config_read(state,args[1],&text,&units);
	if(status!=EFI_SUCCESS)return status;
	efi_hii_config_header header={0};
	if(units>=5&&!memcmp(text,L"GUID=",5*sizeof(char16))){
		status=efi_hii_config_header_read(text,units,0,&header,&error);
		if(status!=EFI_SUCCESS)goto done;
		if(header.alternate||header.end!=units){
			error=header.body;
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
		start=header.content;
	}else if(!to_block){
		status=EFI_INVALID_PARAMETER;
		goto done;
	}
	size_t capacity=args[3],required=0,at=start,valid_end=start;
	if(to_block&&mm_copy_from_user(state->domain->mm,&capacity,args[3],sizeof(uintn_t))){
		status=EFI_INVALID_PARAMETER;
		goto done;
	}
	status=EFI_SUCCESS;
	while(at<units){
		efi_hii_config_range range;
		status=efi_hii_config_range_read(text,units,at,to_block,&range);
		if(status!=EFI_SUCCESS){
			error=at;
			break;
		}
		required=MAX(required,range.offset+range.width);
		at=valid_end=range.end;
	}
	if(to_block){
		/* Size discovery and short buffers never change any byte, including a valid prefix. */
		if(required>capacity||!args[2]){
			if(mm_copy_to_user(state->domain->mm,args[3],&required,sizeof(uintn_t)))status=EFI_INVALID_PARAMETER;
			else status=EFI_BUFFER_TOO_SMALL;
			error=0;
			goto done;
		}
		if(required>EFI_HII_CONFIG_BLOCK_LIMIT){
			status=EFI_OUT_OF_RESOURCES;
			error=0;
			goto done;
		}
		for(at=start;at<valid_end;){
			efi_hii_config_range range;
			(void)efi_hii_config_range_read(text,units,at,true,&range);
			uintn_t destination=args[2]+range.offset;
			if(destination<args[2]||!efi_hii_output(state,destination,range.width)){
				status=EFI_INVALID_PARAMETER;
				error=at;
				goto done;
			}
			at=range.end;
		}
		for(at=start;at<valid_end;){
			efi_hii_config_range range;
			(void)efi_hii_config_range_read(text,units,at,true,&range);
			uint8_t*bytes=malloc(range.width);
			if(!bytes){
				status=EFI_OUT_OF_RESOURCES;
				error=0;
				goto done;
			}
			for(size_t i=0;i<range.width;i++)bytes[i]=efi_hii_config_value_byte(text,&range,i);
			int failed=mm_copy_to_user(state->domain->mm,args[2]+range.offset,bytes,range.width);
			free(bytes);
			if(failed){
				status=EFI_INVALID_PARAMETER;
				error=at;
				goto done;
			}
			at=range.end;
		}
		if(status==EFI_SUCCESS){
			uintn_t highest=required?required-1:0;
			if(mm_copy_to_user(state->domain->mm,args[3],&highest,sizeof(highest)))status=EFI_INVALID_PARAMETER;
		}
	}else if(status==EFI_SUCCESS){
		efi_hii_config_buffer output={0};
		status=efi_hii_config_append(&output,text,start);
		for(at=start;status==EFI_SUCCESS&&at<units;){
			efi_hii_config_range range;
			(void)efi_hii_config_range_read(text,units,at,false,&range);
			if(range.offset>capacity||range.width>capacity-range.offset){
				status=EFI_DEVICE_ERROR;
				error=at;
				break;
			}
			if(range.width>(EFI_HII_CONFIG_UNIT_LIMIT-output.units)/2){
				status=EFI_OUT_OF_RESOURCES;
				break;
			}
			uint8_t*bytes=malloc(range.width);
			if(!bytes){
				status=EFI_OUT_OF_RESOURCES;
				break;
			}
			if(args[2]>UINTN_MAX-range.offset||mm_copy_from_user(state->domain->mm,bytes,args[2]+range.offset,range.width))
				status=EFI_INVALID_PARAMETER;
			efi_hii_config_range normalized=range;
			normalized.offset=0;
			if(status==EFI_SUCCESS)status=efi_hii_config_range_encode(&output,text,&normalized,bytes,range.width);
			free(bytes);
			at=range.end;
		}
		if(status==EFI_SUCCESS)status=efi_hii_config_emit(state,output.text,output.units,args[4]);
		free(output.text);
	}
done:
	if(status==EFI_SUCCESS)error=units;
	if(status==EFI_OUT_OF_RESOURCES)error=0;
	if(efi_hii_config_progress(state,progress,args[1],error)!=EFI_SUCCESS)status=EFI_INVALID_PARAMETER;
	efi_hii_config_header_free(&header);
	free(text);
	return status;
}
