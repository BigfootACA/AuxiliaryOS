/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-key.h"
#include<string.h>
#include<limits.h>

typedef enum terminal_character{
	TERMINAL_ESCAPE=0x1B,
	TERMINAL_DELETE=0x7F,
	TERMINAL_REPLACEMENT=0xFFFD,
}terminal_character;

typedef enum terminal_key_parameter{
	TERMINAL_PARAM_HOME=1,
	TERMINAL_PARAM_INSERT=2,
	TERMINAL_PARAM_DELETE=3,
	TERMINAL_PARAM_END=4,
	TERMINAL_PARAM_PAGE_UP=5,
	TERMINAL_PARAM_PAGE_DOWN=6,
	TERMINAL_PARAM_HOME_ALT=7,
	TERMINAL_PARAM_END_ALT=8,
	TERMINAL_PARAM_F1=11,
	TERMINAL_PARAM_F2=12,
	TERMINAL_PARAM_F3=13,
	TERMINAL_PARAM_F4=14,
	TERMINAL_PARAM_F5=15,
	TERMINAL_PARAM_F6=17,
	TERMINAL_PARAM_F7=18,
	TERMINAL_PARAM_F8=19,
	TERMINAL_PARAM_F9=20,
	TERMINAL_PARAM_F10=21,
	TERMINAL_PARAM_F11=23,
	TERMINAL_PARAM_F12=24,
}terminal_key_parameter;

static unsigned emit_scan(uint16_t scan,efi_key_data*output){
	*output=(efi_key_data){.key={.scan_code=scan}};
	return 1;
}

static unsigned emit_character(uint32_t codepoint,efi_key_data*output){
	if(!codepoint)return 0;
	if(codepoint==TERMINAL_DELETE)codepoint=CHAR_BACKSPACE;
	if(codepoint<=UINT16_MAX){
		*output=(efi_key_data){.key={.unicode_char=(char16)codepoint}};
		return 1;
	}
	codepoint-=0x10000;
	output[0]=(efi_key_data){.key={.unicode_char=(char16)(0xD800+(codepoint>>10))}};
	output[1]=(efi_key_data){.key={.unicode_char=(char16)(0xDC00+(codepoint&0x3FF))}};
	return 2;
}

void efi_terminal_key_reset(efi_terminal_key_decoder*decoder){
	memset(decoder,0,sizeof(*decoder));
}

unsigned efi_terminal_key_expire(efi_terminal_key_decoder*decoder,uint64_t now,efi_key_data*output){
	if(decoder->escape==EFI_TERMINAL_ESCAPE_NONE||now<decoder->escape_deadline)return 0;
	decoder->escape=EFI_TERMINAL_ESCAPE_NONE;
	decoder->parameter=0;
	return emit_scan(SCAN_ESC,output);
}

static uint16_t cursor_key(uint8_t byte){
	switch(byte){
		case 'A':return SCAN_UP;
		case 'B':return SCAN_DOWN;
		case 'C':return SCAN_RIGHT;
		case 'D':return SCAN_LEFT;
		case 'H':return SCAN_HOME;
		case 'F':return SCAN_END;
		default:return SCAN_NULL;
	}
}

static uint16_t numbered_key(unsigned parameter){
	static const uint16_t scans[]={
		[TERMINAL_PARAM_HOME]=SCAN_HOME,
		[TERMINAL_PARAM_INSERT]=SCAN_INSERT,
		[TERMINAL_PARAM_DELETE]=SCAN_DELETE,
		[TERMINAL_PARAM_END]=SCAN_END,
		[TERMINAL_PARAM_PAGE_UP]=SCAN_PAGE_UP,
		[TERMINAL_PARAM_PAGE_DOWN]=SCAN_PAGE_DOWN,
		[TERMINAL_PARAM_HOME_ALT]=SCAN_HOME,
		[TERMINAL_PARAM_END_ALT]=SCAN_END,
		[TERMINAL_PARAM_F1]=SCAN_F1,
		[TERMINAL_PARAM_F2]=SCAN_F2,
		[TERMINAL_PARAM_F3]=SCAN_F3,
		[TERMINAL_PARAM_F4]=SCAN_F4,
		[TERMINAL_PARAM_F5]=SCAN_F5,
		[TERMINAL_PARAM_F6]=SCAN_F6,
		[TERMINAL_PARAM_F7]=SCAN_F7,
		[TERMINAL_PARAM_F8]=SCAN_F8,
		[TERMINAL_PARAM_F9]=SCAN_F9,
		[TERMINAL_PARAM_F10]=SCAN_F10,
		[TERMINAL_PARAM_F11]=SCAN_F11,
		[TERMINAL_PARAM_F12]=SCAN_F12,
	};
	if(parameter>=ARRAY_SIZE(scans))return SCAN_NULL;
	return scans[parameter];
}

static unsigned escape_byte(efi_terminal_key_decoder*decoder,uint8_t byte,efi_key_data*output,bool*consumed){
	*consumed=true;
	uint16_t scan=SCAN_NULL;
	switch(decoder->escape){
		case EFI_TERMINAL_ESCAPE_BEGIN:
			if(byte=='['){
				decoder->escape=EFI_TERMINAL_ESCAPE_CSI;
				decoder->parameter=0;
				decoder->parameter_ignored=false;
				return 0;
			}
			if(byte=='O'){
				decoder->escape=EFI_TERMINAL_ESCAPE_SS3;
				return 0;
			}
			decoder->escape=EFI_TERMINAL_ESCAPE_NONE;
			*consumed=false;
			return emit_scan(SCAN_ESC,output);
		case EFI_TERMINAL_ESCAPE_CSI:
			if(byte>='0'&&byte<='9'){
				if(decoder->parameter_ignored)return 0;
				if(decoder->parameter>(UINT16_MAX-(byte-'0'))/10){
					decoder->escape=EFI_TERMINAL_ESCAPE_NONE;
					return emit_scan(SCAN_ESC,output);
				}
				decoder->parameter=decoder->parameter*10+(byte-'0');
				return 0;
			}
			if(byte==';'){
				/* Terminal modifier encodings cannot identify physical left/right keys. */
				decoder->parameter_ignored=true;
				return 0;
			}
			if(byte=='~')scan=numbered_key(decoder->parameter);
			else scan=cursor_key(byte);
			if(byte=='Z'){
				decoder->escape=EFI_TERMINAL_ESCAPE_NONE;
				return emit_character(CHAR_TAB,output);
			}
			break;
		case EFI_TERMINAL_ESCAPE_SS3:
			switch(byte){
				case 'P':scan=SCAN_F1;break;
				case 'Q':scan=SCAN_F2;break;
				case 'R':scan=SCAN_F3;break;
				case 'S':scan=SCAN_F4;break;
				default:scan=cursor_key(byte);break;
			}
			break;
		case EFI_TERMINAL_ESCAPE_NONE:
			*consumed=false;
			return 0;
	}
	decoder->escape=EFI_TERMINAL_ESCAPE_NONE;
	return scan?emit_scan(scan,output):0;
}

unsigned efi_terminal_key_feed(efi_terminal_key_decoder*decoder,uint8_t byte,uint64_t now,efi_key_data*output){
	unsigned written=efi_terminal_key_expire(decoder,now,output);
	if(decoder->escape!=EFI_TERMINAL_ESCAPE_NONE){
		bool consumed;
		written+=escape_byte(decoder,byte,output+written,&consumed);
		if(consumed)return written;
	}
	if(decoder->utf8_remaining){
		if((byte&0xC0)==0x80){
			decoder->codepoint=(decoder->codepoint<<6)|(byte&0x3F);
			if(--decoder->utf8_remaining)return written;
			uint32_t codepoint=decoder->codepoint;
			if(codepoint<decoder->minimum||codepoint>0x10FFFF||(codepoint>=0xD800&&codepoint<=0xDFFF))
				codepoint=TERMINAL_REPLACEMENT;
			return written+emit_character(codepoint,output+written);
		}
		decoder->utf8_remaining=0;
		written+=emit_character(TERMINAL_REPLACEMENT,output+written);
	}
	if(byte==TERMINAL_ESCAPE){
		decoder->escape=EFI_TERMINAL_ESCAPE_BEGIN;
		decoder->parameter=0;
		decoder->parameter_ignored=false;
		decoder->escape_deadline=now>UINT64_MAX-EFI_TERMINAL_ESCAPE_MS?UINT64_MAX:now+EFI_TERMINAL_ESCAPE_MS;
		return written;
	}
	if(byte<0x80)return written+emit_character(byte,output+written);
	if(byte>=0xC2&&byte<=0xDF){
		decoder->codepoint=byte&0x1F;
		decoder->minimum=0x80;
		decoder->utf8_remaining=1;
	}else if(byte>=0xE0&&byte<=0xEF){
		decoder->codepoint=byte&0x0F;
		decoder->minimum=0x800;
		decoder->utf8_remaining=2;
	}else if(byte>=0xF0&&byte<=0xF4){
		decoder->codepoint=byte&0x07;
		decoder->minimum=0x10000;
		decoder->utf8_remaining=3;
	}else written+=emit_character(TERMINAL_REPLACEMENT,output+written);
	return written;
}
