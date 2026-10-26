/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<limits.h>
#include<elf.h>
#include<stdbool.h>
#include<string.h>
#include"reloc.h"

size_t module_reloc_size(unsigned machine,unsigned type){
	if(machine==EM_X86_64){
		switch(type){
			case R_X86_64_NONE:return 0;
			case R_X86_64_64:case R_X86_64_PC64:return 8;
			case R_X86_64_PC32:case R_X86_64_PLT32:
			case R_X86_64_32:case R_X86_64_32S:return 4;
			default:return SIZE_MAX;
		}
	}
	if(machine==EM_AARCH64){
		switch(type){
			case R_AARCH64_NONE:return 0;
			case R_AARCH64_ABS64:case R_AARCH64_PREL64:return 8;
			case R_AARCH64_ABS16:case R_AARCH64_PREL16:return 2;
			case R_AARCH64_ABS32:case R_AARCH64_PREL32:
			case R_AARCH64_CALL26:case R_AARCH64_JUMP26:
			case R_AARCH64_ADR_PREL_LO21:case R_AARCH64_ADR_PREL_PG_HI21:
			case R_AARCH64_ADR_PREL_PG_HI21_NC:case R_AARCH64_ADD_ABS_LO12_NC:
			case R_AARCH64_LDST8_ABS_LO12_NC:case R_AARCH64_LDST16_ABS_LO12_NC:
			case R_AARCH64_LDST32_ABS_LO12_NC:case R_AARCH64_LDST64_ABS_LO12_NC:
			case R_AARCH64_LDST128_ABS_LO12_NC:
			case R_AARCH64_MOVW_UABS_G0:case R_AARCH64_MOVW_UABS_G0_NC:
			case R_AARCH64_MOVW_UABS_G1:case R_AARCH64_MOVW_UABS_G1_NC:
			case R_AARCH64_MOVW_UABS_G2:case R_AARCH64_MOVW_UABS_G2_NC:
			case R_AARCH64_MOVW_UABS_G3:return 4;
			default:return SIZE_MAX;
		}
	}
	return SIZE_MAX;
}

static bool signed_fit(__int128 value,unsigned bits){
	return value>=-((__int128)1<<(bits-1))&&value<((__int128)1<<(bits-1));
}

int module_reloc_apply(unsigned machine,unsigned type,void*place,uint64_t symbol,int64_t addend,uint64_t address){
	__int128 value=(uint64_t)(symbol+(uint64_t)addend);
	__int128 relative=(int64_t)((uint64_t)value-address);
	uint64_t u64;
	uint32_t insn,u32;
	uint16_t u16;
	unsigned shift=0;
	if(module_reloc_size(machine,type)==SIZE_MAX)return ENOTSUP;
	if(!type)return 0;
	if(machine==EM_AARCH64&&type>=R_AARCH64_MOVW_UABS_G0&&(address&3))return EINVAL;
	if(machine==EM_X86_64){
		switch(type){
			case R_X86_64_64:u64=value;memcpy(place,&u64,8);return 0;
			case R_X86_64_PC64:u64=relative;memcpy(place,&u64,8);return 0;
			case R_X86_64_32:if(value<0||value>UINT32_MAX)return ERANGE;break;
			case R_X86_64_32S:
				value=(int64_t)(uint64_t)value;
				if(!signed_fit(value,32))return ERANGE;
				break;
			default:value=relative;if(!signed_fit(value,32))return ERANGE;break;
		}
		u32=value;memcpy(place,&u32,4);return 0;
	}
	switch(type){
		case R_AARCH64_ABS64:u64=value;memcpy(place,&u64,8);return 0;
		case R_AARCH64_PREL64:u64=relative;memcpy(place,&u64,8);return 0;
		case R_AARCH64_PREL32:value=relative;
			if(!signed_fit(value,32))return ERANGE;
			break;
		case R_AARCH64_ABS32:if(value>UINT32_MAX)return ERANGE;break;
		case R_AARCH64_PREL16:value=relative;
			if(!signed_fit(value,16))return ERANGE;
			/* fall through */
		case R_AARCH64_ABS16:
			if(type==R_AARCH64_ABS16&&value>UINT16_MAX)return ERANGE;
			u16=value;memcpy(place,&u16,2);return 0;
		default:goto instruction;
	}
	u32=value;memcpy(place,&u32,4);return 0;
instruction:
	memcpy(&insn,place,4);
	switch(type){
		case R_AARCH64_CALL26:case R_AARCH64_JUMP26:
			if((relative&3)||!signed_fit(relative,28))return ERANGE;
			insn=(insn&0xfc000000)|(((uint64_t)relative>>2)&0x03ffffff);break;
		case R_AARCH64_ADR_PREL_PG_HI21:case R_AARCH64_ADR_PREL_PG_HI21_NC:
			relative=(int64_t)(((uint64_t)value&~UINT64_C(4095))-(address&~UINT64_C(4095)));
			relative>>=12;
			/* fall through */
		case R_AARCH64_ADR_PREL_LO21:
			if(type!=R_AARCH64_ADR_PREL_PG_HI21_NC&&!signed_fit(relative,21))return ERANGE;
			insn=(insn&~UINT32_C(0x60ffffe0))|(((uint64_t)relative&3)<<29)|((((uint64_t)relative>>2)&0x7ffff)<<5);break;
		case R_AARCH64_LDST128_ABS_LO12_NC:shift=4;goto low12;
		case R_AARCH64_LDST64_ABS_LO12_NC:shift=3;goto low12;
		case R_AARCH64_LDST32_ABS_LO12_NC:shift=2;goto low12;
		case R_AARCH64_LDST16_ABS_LO12_NC:shift=1;goto low12;
		case R_AARCH64_LDST8_ABS_LO12_NC:case R_AARCH64_ADD_ABS_LO12_NC:
low12:
			if(value&(((unsigned)1<<shift)-1))return ERANGE;
			insn=(insn&~UINT32_C(0x003ffc00))|((((uint64_t)value&4095)>>shift)<<10);break;
		default:
			switch(type){
				case R_AARCH64_MOVW_UABS_G0:case R_AARCH64_MOVW_UABS_G0_NC:shift=0;break;
				case R_AARCH64_MOVW_UABS_G1:case R_AARCH64_MOVW_UABS_G1_NC:shift=16;break;
				case R_AARCH64_MOVW_UABS_G2:case R_AARCH64_MOVW_UABS_G2_NC:shift=32;break;
				default:shift=48;break;
			}
			if((type==R_AARCH64_MOVW_UABS_G0||type==R_AARCH64_MOVW_UABS_G1||type==R_AARCH64_MOVW_UABS_G2)&&
				(value<0||value>>((unsigned)shift+16)))return ERANGE;
			insn=(insn&~UINT32_C(0x001fffe0))|((((uint64_t)value>>shift)&65535)<<5);break;
	}
	memcpy(place,&insn,4);
	return 0;
}
