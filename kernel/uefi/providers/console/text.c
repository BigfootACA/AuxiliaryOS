/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"console-private.h"
#include<stdio.h>

#define EFI_CONSOLE_COLUMNS 80U
#define EFI_CONSOLE_ROWS 25U
#define EFI_CONSOLE_STRING_LIMIT 32768U

void efi_console_mirror_mode(efi_console_device*device){
	memcpy((void*)mm_phys_to_virt(device->mode_address),&device->text_mode,sizeof(device->text_mode));
}

int efi_console_write_bytes(efi_console_device*device,const void*data,size_t length){
	file*stream=NULL;
	tty_endpoint*endpoint=NULL;
	/* A standard console nobody redirected writes where the caller's stream goes. */
	if(!device->bound_endpoint){
		if(device->source==EFI_CONSOLE_SOURCE_STANDARD_OUTPUT)stream=fd_get(EFI_CONSOLE_FD_OUTPUT);
		else if(device->source==EFI_CONSOLE_SOURCE_STANDARD_ERROR)stream=fd_get(EFI_CONSOLE_FD_ERROR);
	}
	if(stream)endpoint=tty_endpoint_get_for_file(stream);
	else endpoint=tty_endpoint_ref(device->endpoint);
	size_t done=0;
	int r=0;
	while(done<length){
		size_t written=0;
		if(endpoint)r=tty_endpoint_write(endpoint,false,(const uint8_t*)data+done,length-done,&written);
		else if(stream)r=file_write(stream,(const uint8_t*)data+done,length-done,&written);
		else r=ENODEV;
		if(r||!written){
			r=r?:EIO;
			break;
		}
		done+=written;
	}
	tty_endpoint_put(endpoint);
	file_unref(stream);
	return r;
}

static int snapshot_string(efi_domain*domain,uintn_t address,char16**output,size_t*length){
	if(!address)return EFAULT;
	size_t capacity=128;
	char16*string=malloc(capacity*sizeof(*string));
	if(!string)return ENOMEM;
	for(size_t i=0;i<EFI_CONSOLE_STRING_LIMIT;i++){
		if(i==capacity){
			capacity=MIN(capacity*2,(size_t)EFI_CONSOLE_STRING_LIMIT);
			char16*larger=realloc(string,capacity*sizeof(*string));
			if(!larger){
				free(string);
				return ENOMEM;
			}
			string=larger;
		}
		if(address>UINTN_MAX-i*sizeof(*string)||mm_copy_from_user(domain->mm,&string[i],address+i*sizeof(*string),sizeof(*string))){
			free(string);
			return EFAULT;
		}
		if(!string[i]){
			*output=string;
			*length=i;
			return 0;
		}
	}
	free(string);
	return EINVAL;
}

static unsigned encode_character(uint32_t codepoint,char*bytes){
	if(codepoint<0x80){
		bytes[0]=codepoint;
		return 1;
	}
	if(codepoint<0x800){
		bytes[0]=0xC0|(codepoint>>6);
		bytes[1]=0x80|(codepoint&0x3F);
		return 2;
	}
	if(codepoint<0x10000){
		bytes[0]=0xE0|(codepoint>>12);
		bytes[1]=0x80|((codepoint>>6)&0x3F);
		bytes[2]=0x80|(codepoint&0x3F);
		return 3;
	}
	bytes[0]=0xF0|(codepoint>>18);
	bytes[1]=0x80|((codepoint>>12)&0x3F);
	bytes[2]=0x80|((codepoint>>6)&0x3F);
	bytes[3]=0x80|(codepoint&0x3F);
	return 4;
}

static void advance_cursor(efi_simple_text_output_mode*mode,uint32_t codepoint){
	switch(codepoint){
		case CHAR_NULL:break;
		case CHAR_BACKSPACE:if(mode->cursor_col)mode->cursor_col--;break;
		case CHAR_CARRIAGE_RETURN:mode->cursor_col=0;break;
		case CHAR_LINEFEED:if(mode->cursor_row+1<EFI_CONSOLE_ROWS)mode->cursor_row++;break;
		default:
			if(++mode->cursor_col==EFI_CONSOLE_COLUMNS){
				mode->cursor_col=0;
				if(mode->cursor_row+1<EFI_CONSOLE_ROWS)mode->cursor_row++;
			}
			break;
	}
}

static efi_status output_text(efi_console_device*device,const char16*string,size_t length,bool test){
	efi_status status=EFI_SUCCESS;
	char bytes[512];
	size_t used=0;
	efi_simple_text_output_mode next=device->text_mode;
	for(size_t i=0;i<length;i++){
		uint32_t codepoint=string[i];
		if(codepoint>=0xD800&&codepoint<=0xDBFF&&i+1<length&&string[i+1]>=0xDC00&&string[i+1]<=0xDFFF)
			codepoint=0x10000+((codepoint-0xD800)<<10)+(string[++i]-0xDC00);
		else if(codepoint>=0xD800&&codepoint<=0xDFFF){
			status=test?EFI_UNSUPPORTED:EFI_WARN_UNKNOWN_GLYPH;
			continue;
		}
		if(codepoint<0x20&&codepoint!=CHAR_BACKSPACE&&codepoint!=CHAR_LINEFEED&&codepoint!=CHAR_CARRIAGE_RETURN&&codepoint!=CHAR_TAB){
			status=test?EFI_UNSUPPORTED:EFI_WARN_UNKNOWN_GLYPH;
			continue;
		}
		if(test)continue;
		if(used+8>sizeof(bytes)){
			if(efi_console_write_bytes(device,bytes,used)){
				status=EFI_DEVICE_ERROR;
				break;
			}
			device->text_mode=next;
			used=0;
		}
		/* A serial terminal's TAB stops differ from the UEFI single-cell advance. */
		if(codepoint==CHAR_BACKSPACE&&!next.cursor_col)continue;
		if(codepoint==CHAR_TAB)bytes[used++]=' ';
		else used+=encode_character(codepoint,bytes+used);
		bool wrapping=codepoint!=CHAR_LINEFEED&&next.cursor_col+1==EFI_CONSOLE_COLUMNS;
		advance_cursor(&next,codepoint);
		if(wrapping&&next.cursor_col==0){
			bytes[used++]='\r';
			bytes[used++]='\n';
		}
	}
	if(!test&&status!=EFI_DEVICE_ERROR){
		if(used&&efi_console_write_bytes(device,bytes,used))status=EFI_DEVICE_ERROR;
		else device->text_mode=next;
	}
	if(!test)efi_console_mirror_mode(device);
	return status;
}

static efi_status output_string(efi_console_device*device,uintn_t address,bool test){
	char16*string=NULL;
	size_t length=0;
	int r=snapshot_string(device->state->domain,address,&string,&length);
	if(r)return r==ENOMEM?EFI_OUT_OF_RESOURCES:EFI_INVALID_PARAMETER;
	efi_status status=output_text(device,string,length,test);
	free(string);
	return status;
}

efi_status efi_console_text_write(efi_console_device*device,const char16*text){
	if(!device||!text)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&device->text_lock);
	efi_status status=EFI_SUCCESS;
	if(!__atomic_load_n(&device->present,__ATOMIC_ACQUIRE))status=EFI_DEVICE_ERROR;
	else status=output_text(device,text,wcslen(text),false);
	mutex_unlock(&device->text_lock);
	return status;
}

efi_status efi_console_erase_line(efi_console_device*device){
	static const char sequence[]="\033[2K";
	if(!device)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&device->text_lock);
	efi_status status=EFI_SUCCESS;
	if(!__atomic_load_n(&device->present,__ATOMIC_ACQUIRE))status=EFI_DEVICE_ERROR;
	else if(efi_console_write_bytes(device,sequence,sizeof(sequence)-1))status=EFI_DEVICE_ERROR;
	mutex_unlock(&device->text_lock);
	return status;
}

void efi_console_mode_save(efi_console_device*device,efi_simple_text_output_mode*mode){
	if(!device||!mode)return;
	mutex_lock_uninterruptible(&device->text_lock);
	*mode=device->text_mode;
	mutex_unlock(&device->text_lock);
}

efi_status efi_console_mode_restore(efi_console_device*device,const efi_simple_text_output_mode*mode){
	if(!device||!mode)return EFI_INVALID_PARAMETER;
	uint64_t args[]={0,mode->cursor_col,mode->cursor_row};
	efi_status status=efi_console_text(device,EFI_CONSOLE_TEXT_POSITION,args);
	if(status!=EFI_SUCCESS)return status;
	mutex_lock_uninterruptible(&device->text_lock);
	bool visible=device->text_mode.cursor_visible;
	mutex_unlock(&device->text_lock);
	if(visible!=mode->cursor_visible){
		uint64_t cursor[]={0,mode->cursor_visible?1:0};
		status=efi_console_text(device,EFI_CONSOLE_TEXT_CURSOR,cursor);
	}
	return status;
}

efi_status efi_console_text(efi_console_device*device,efi_console_method method,const uint64_t*args){
	efi_domain*domain=device->state->domain;
	efi_status status=EFI_SUCCESS;
	char sequence[80]={0};
	size_t length=0;
	mutex_lock_uninterruptible(&device->text_lock);
	if(!__atomic_load_n(&device->present,__ATOMIC_ACQUIRE)){
		status=EFI_DEVICE_ERROR;
		goto done;
	}
	if(method==EFI_CONSOLE_TEXT_OUTPUT||method==EFI_CONSOLE_TEXT_TEST){
		status=output_string(device,args[1],method==EFI_CONSOLE_TEXT_TEST);
		goto done;
	}
	efi_simple_text_output_mode next=device->text_mode;
	switch(method){
		case EFI_CONSOLE_TEXT_QUERY_MODE:{
			uintn_t columns=EFI_CONSOLE_COLUMNS,rows=EFI_CONSOLE_ROWS;
			if(args[1])status=EFI_UNSUPPORTED;
			else if(!efi_service_protocol_output(domain->mm,args[2],sizeof(columns))||!efi_service_protocol_output(domain->mm,args[3],sizeof(rows)))
				status=EFI_INVALID_PARAMETER;
			else if(mm_copy_to_user(domain->mm,args[2],&columns,sizeof(columns))||mm_copy_to_user(domain->mm,args[3],&rows,sizeof(rows)))
				status=EFI_INVALID_PARAMETER;
			break;
		}
		case EFI_CONSOLE_TEXT_RESET:
			next.attribute.num=EFI_LIGHTGRAY;
			next.cursor_visible=true;
			length=snprintf(sequence,sizeof(sequence),"\033[0;37;40m\033[?25h\033[2J\033[H");
			next.mode=0;
			next.cursor_col=next.cursor_row=0;
			break;
		case EFI_CONSOLE_TEXT_SET_MODE:
			if(args[1]){
				status=EFI_UNSUPPORTED;
				break;
			}
			__attribute__((fallthrough));
		case EFI_CONSOLE_TEXT_CLEAR:
			next.mode=0;
			next.cursor_col=next.cursor_row=0;
			length=snprintf(sequence,sizeof(sequence),"\033[2J\033[H");
			break;
		case EFI_CONSOLE_TEXT_SET_ATTRIBUTE:{
			static const uint8_t ansi[]={0,4,2,6,1,5,3,7};
			if(args[1]>0x7F){
				status=EFI_UNSUPPORTED;
				break;
			}
			next.attribute.num=args[1];
			unsigned foreground=args[1]&8?90:30;
			length=snprintf(sequence,sizeof(sequence),"\033[%u;%um",foreground+ansi[args[1]&7],40+ansi[(args[1]>>4)&7]);
			break;
		}
		case EFI_CONSOLE_TEXT_POSITION:
			if(args[1]>=EFI_CONSOLE_COLUMNS||args[2]>=EFI_CONSOLE_ROWS)status=EFI_UNSUPPORTED;
			else{
				next.cursor_col=args[1];
				next.cursor_row=args[2];
				length=snprintf(sequence,sizeof(sequence),"\033[%u;%uH",(unsigned)args[2]+1,(unsigned)args[1]+1);
			}
			break;
		case EFI_CONSOLE_TEXT_CURSOR:
			next.cursor_visible=args[1]!=0;
			length=snprintf(sequence,sizeof(sequence),"\033[?25%c",next.cursor_visible?'h':'l');
			break;
		default:status=EFI_UNSUPPORTED;break;
	}
	if(status==EFI_SUCCESS&&length&&efi_console_write_bytes(device,sequence,length))status=EFI_DEVICE_ERROR;
	if(status==EFI_SUCCESS){
		device->text_mode=next;
		efi_console_mirror_mode(device);
	}
done:
	mutex_unlock(&device->text_lock);
	return status;
}
