/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include<stdio.h>

static int output_bytes(int fd,const char*buffer,size_t length){
	file*output=fd_get(fd);
	int r=EBADF;
	size_t done=0;
	if(!output)return r;
	while(done<length){
		size_t written=0;
		r=file_write(output,buffer+done,length-done,&written);
		if(r||!written){
			r=r?:EIO;
			break;
		}
		done+=written;
	}
	file_unref(output);
	return r;
}

static efi_status output_string(efi_execution*image,uintn_t pointer,int fd,bool test){
	char buffer[256];
	size_t used=0;
	efi_status result=EFI_SUCCESS;
	for(size_t i=0;i<32768;i++){
		uint16_t unit;
		uint32_t code;
		if(pointer>UINTN_MAX-2*i||mm_copy_from_user(image->domain->mm,&unit,pointer+2*i,2))return EFI_INVALID_PARAMETER;
		if(!unit){
			if(!test&&used&&output_bytes(fd,buffer,used))return EFI_DEVICE_ERROR;
			return result;
		}
		code=unit;
		if(unit>=0xD800&&unit<=0xDBFF){
			uint16_t low;
			if(pointer>UINTN_MAX-2*(i+1)||mm_copy_from_user(image->domain->mm,&low,pointer+2*(i+1),2))return EFI_INVALID_PARAMETER;
			if(low>=0xDC00&&low<=0xDFFF)code=0x10000+((unit-0xD800)<<10)+(low-0xDC00),i++;
			else code=0xFFFD,result=EFI_WARN_UNKNOWN_GLYPH;
		}else if(unit>=0xDC00&&unit<=0xDFFF)code=0xFFFD,result=EFI_WARN_UNKNOWN_GLYPH;
		if(test)continue;
		if(used+4>sizeof(buffer)){
			if(output_bytes(fd,buffer,used))return EFI_DEVICE_ERROR;
			used=0;
		}
		if(code<0x80)buffer[used++]=code;
		else if(code<0x800){
			buffer[used++]=0xC0|(code>>6);
			buffer[used++]=0x80|(code&0x3F);
		}else if(code<0x10000){
			buffer[used++]=0xE0|(code>>12);
			buffer[used++]=0x80|((code>>6)&0x3F);
			buffer[used++]=0x80|(code&0x3F);
		}else{
			buffer[used++]=0xF0|(code>>18);
			buffer[used++]=0x80|((code>>12)&0x3F);
			buffer[used++]=0x80|((code>>6)&0x3F);
			buffer[used++]=0x80|(code&0x3F);
		}
	}
	return EFI_INVALID_PARAMETER;
}

efi_status efi_service_console(efi_execution*image,efi_service_id service,const uint64_t*args){
	efi_domain*domain=image->domain;
	uintn_t first=domain->tables+offsetof(efi_execution_tables,output);
	unsigned index;
	efi_execution_tables*tables;
	efi_simple_text_output_mode*mode;
	char sequence[64]={0};
	size_t length=0;
	efi_status status=EFI_SUCCESS;
	if(args[0]==first)index=0;
	else if(args[0]==first+sizeof(efi_simple_text_output_protocol))index=1;
	else return EFI_INVALID_PARAMETER;
	if(service==EFI_SVC_TEXT_OUTPUT_STRING||service==EFI_SVC_TEXT_TEST_STRING)
		return output_string(image,args[1],index+1,service==EFI_SVC_TEXT_TEST_STRING);
	mutex_lock_uninterruptible(&domain->lock);
	tables=(void*)mm_phys_to_virt(domain->tables);
	mode=&tables->mode[index];
	if(service==EFI_SVC_TEXT_QUERY_MODE){
		uintn_t columns=80,rows=25;
		if(args[1])status=EFI_UNSUPPORTED;
		else if(mm_copy_to_user(domain->mm,args[2],&columns,sizeof(columns))||mm_copy_to_user(domain->mm,args[3],&rows,sizeof(rows)))
			status=EFI_INVALID_PARAMETER;
	}else if(service==EFI_SVC_TEXT_RESET||service==EFI_SVC_TEXT_SET_MODE||service==EFI_SVC_TEXT_CLEAR_SCREEN){
		if(service==EFI_SVC_TEXT_SET_MODE&&args[1])status=EFI_UNSUPPORTED;
		else{
			mode->mode=0;
			mode->cursor_col=mode->cursor_row=0;
			memcpy(sequence,"\033[2J\033[H",7);
			length=7;
		}
	}else if(service==EFI_SVC_TEXT_SET_ATTRIBUTE){
		if(args[1]>0x7F)status=EFI_UNSUPPORTED;
		else{
			static const uint8_t ansi[]={0,4,2,6,1,5,3,7};
			mode->attribute.num=args[1];
			unsigned foreground=(args[1]&8)?90:30;
			length=snprintf(sequence,sizeof(sequence),"\033[%u;%um",foreground+ansi[args[1]&7],40+ansi[(args[1]>>4)&7]);
		}
	}else if(service==EFI_SVC_TEXT_SET_CURSOR_POSITION){
		if(args[1]>=80||args[2]>=25)status=EFI_UNSUPPORTED;
		else{
			mode->cursor_col=args[1];
			mode->cursor_row=args[2];
			length=snprintf(sequence,sizeof(sequence),"\033[%u;%uH",(unsigned)args[2]+1,(unsigned)args[1]+1);
		}
	}else if(service==EFI_SVC_TEXT_ENABLE_CURSOR){
		mode->cursor_visible=args[1]!=0;
		length=snprintf(sequence,sizeof(sequence),"\033[?25%c",args[1]?'h':'l');
	}else status=EFI_UNSUPPORTED;
	mutex_unlock(&domain->lock);
	if(status==EFI_SUCCESS&&length&&output_bytes(index+1,sequence,length))return EFI_DEVICE_ERROR;
	return status;
}
