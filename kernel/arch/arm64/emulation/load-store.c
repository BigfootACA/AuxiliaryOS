/* SPDX-License-Identifier: LGPL-3.0-or-later */

/* Address/width decoding follows Arm DDI0487M.c and the EFI wrapper's
 * interp_aarch64.c. LDPSW and literal LDRSW read four-byte signed words. */
#include<arch/arm64/emulated-memory.h>
#include<errno.h>
#include<string.h>

#define ARM64_MEMORY_REGISTER_MASK 31U
#define ARM64_MEMORY_SP 31U
#define ARM64_MEMORY_VECTOR_BIT UINT32_C(0x04000000)
#define ARM64_MEMORY_LOAD_BIT UINT32_C(0x00400000)
#define ARM64_MEMORY_REGISTER_OFFSET_BIT UINT32_C(0x00200000)
#define ARM64_MEMORY_UNSIGNED_OFFSET_BIT UINT32_C(0x01000000)

typedef enum memory_encoding{
	MEMORY_PAIR_MASK=0x3a000000,
	MEMORY_PAIR=0x28000000,
	MEMORY_SINGLE_MASK=0x3b000000,
	MEMORY_LITERAL=0x18000000,
	MEMORY_UNSCALED=0x38000000,
	MEMORY_UNSIGNED=0x39000000,
	MEMORY_ORDERED_MASK=0x3fbffc00,
	MEMORY_ORDERED=0x089ffc00,
	MEMORY_STRUCTURE_MASK=0xbf000000,
	MEMORY_STRUCTURE_MULTIPLE=0x0c000000,
	MEMORY_STRUCTURE_LANE=0x0d000000,
}memory_encoding;

typedef enum memory_structure_opcode{
	MEMORY_INTERLEAVE_FOUR=0x0,
	MEMORY_CONSECUTIVE_FOUR=0x2,
	MEMORY_INTERLEAVE_THREE=0x4,
	MEMORY_CONSECUTIVE_THREE=0x6,
	MEMORY_CONSECUTIVE_ONE=0x7,
	MEMORY_INTERLEAVE_TWO=0x8,
	MEMORY_CONSECUTIVE_TWO=0xa,
}memory_structure_opcode;

typedef enum memory_offset_extension{
	MEMORY_UXTW=2,
	MEMORY_LSL=3,
	MEMORY_SXTW=6,
	MEMORY_SXTX=7,
}memory_offset_extension;

typedef enum memory_address_mode{
	MEMORY_NON_TEMPORAL,
	MEMORY_POST_INDEX,
	MEMORY_OFFSET,
	MEMORY_PRE_INDEX,
}memory_address_mode;

typedef struct memory_instruction{
	arm64_emulated_memory_access access;
	uint64_t writeback_value;
	unsigned first;
	unsigned second;
	unsigned base;
	unsigned count;
	unsigned destination_size;
	bool vector;
	bool signed_load;
	bool writeback;
	bool prefetch;
	bool structure;
	bool single_lane;
	bool replicate;
	unsigned fields;
	unsigned vector_size;
	unsigned lane;
}memory_instruction;

static uint64_t sign_extend(uint64_t value,unsigned bits){
	if(bits==64)return value;
	uint64_t sign=UINT64_C(1)<<(bits-1);
	value&=(sign<<1)-1;
	return (value^sign)-sign;
}

static uint64_t data_register(const cpu_context_aarch64*frame,unsigned reg){
	return reg<ARM64_MEMORY_SP?frame->gregs[reg]:0;
}

static uint64_t base_register(const cpu_context_aarch64*frame,unsigned reg){
	return reg==ARM64_MEMORY_SP?frame->sp:frame->gregs[reg];
}

static int decode_pair(const cpu_context_aarch64*frame,uint32_t instruction,memory_instruction*decoded){
	unsigned opc=instruction>>30;
	memory_address_mode mode=(instruction>>23)&3U;
	bool load=!!(instruction&ARM64_MEMORY_LOAD_BIT);
	if(opc==3||(!decoded->vector&&opc==1&&(!load||mode==MEMORY_NON_TEMPORAL)))return ENOSYS;
	decoded->access.element_size=decoded->vector?(4U<<opc):(opc==2?8U:4U);
	decoded->signed_load=!decoded->vector&&opc==1;
	decoded->destination_size=decoded->signed_load?8:decoded->access.element_size;
	decoded->second=(instruction>>10)&ARM64_MEMORY_REGISTER_MASK;
	decoded->count=2;
	decoded->access.write=!load;
	if(load&&decoded->first==decoded->second)return ENOSYS;
	uint64_t offset=sign_extend((instruction>>15)&127U,7)*decoded->access.element_size;
	uint64_t base=base_register(frame,decoded->base);
	decoded->access.address=mode==MEMORY_POST_INDEX?base:base+offset;
	decoded->writeback=mode==MEMORY_POST_INDEX||mode==MEMORY_PRE_INDEX;
	decoded->writeback_value=base+offset;
	return 0;
}

static int decode_literal(const cpu_context_aarch64*frame,uint32_t instruction,memory_instruction*decoded){
	unsigned opc=instruction>>30;
	if(decoded->vector&&opc==3)return ENOSYS;
	decoded->access.element_size=decoded->vector?(4U<<opc):(opc==1?8U:4U);
	decoded->signed_load=!decoded->vector&&opc==2;
	decoded->destination_size=decoded->signed_load?8:decoded->access.element_size;
	decoded->prefetch=!decoded->vector&&opc==3;
	decoded->access.address=frame->elr+(sign_extend((instruction>>5)&UINT32_C(0x7ffff),19)<<2);
	decoded->access.sp_base=false;
	return 0;
}

static int register_offset(const cpu_context_aarch64*frame,uint32_t instruction,unsigned scale,uint64_t*offset){
	unsigned reg=(instruction>>16)&ARM64_MEMORY_REGISTER_MASK;
	memory_offset_extension extension=(instruction>>13)&7U;
	uint64_t value=data_register(frame,reg);
	switch(extension){
		case MEMORY_UXTW:value=(uint32_t)value;break;
		case MEMORY_SXTW:value=sign_extend(value,32);break;
		case MEMORY_LSL:case MEMORY_SXTX:break;
		default:return ENOSYS;
	}
	*offset=value<<(((instruction>>12)&1U)?scale:0);
	return 0;
}

static int decode_single(const cpu_context_aarch64*frame,uint32_t instruction,memory_instruction*decoded){
	unsigned size=instruction>>30,opc=(instruction>>22)&3U;
	if(decoded->vector){
		if((opc&2U)&&size)return ENOSYS;
		size|=(opc&2U)<<1;
		decoded->access.write=!(opc&1U);
	}else{
		if(opc==3&&size>=2)return ENOSYS;
		decoded->access.write=opc==0;
		decoded->prefetch=size==3&&opc==2;
		decoded->signed_load=opc>=2;
	}
	decoded->access.element_size=1U<<size;
	decoded->destination_size=!decoded->vector&&(opc==3||(opc==1&&size<3))?4:8;
	uint64_t base=base_register(frame,decoded->base),offset=0;
	if(instruction&ARM64_MEMORY_UNSIGNED_OFFSET_BIT){
		offset=((instruction>>10)&4095U)*(uint64_t)decoded->access.element_size;
		decoded->access.address=base+offset;
		return 0;
	}
	memory_address_mode mode=(instruction>>10)&3U;
	if(instruction&ARM64_MEMORY_REGISTER_OFFSET_BIT){
		if(mode!=MEMORY_OFFSET)return ENOSYS;
		int error=register_offset(frame,instruction,size,&offset);
		if(error)return error;
		decoded->access.address=base+offset;
		return 0;
	}
	if(decoded->vector&&mode==MEMORY_OFFSET)return ENOSYS;
	if(decoded->prefetch&&mode!=MEMORY_NON_TEMPORAL)return ENOSYS;
	decoded->access.unprivileged=mode==MEMORY_OFFSET;
	offset=sign_extend((instruction>>12)&511U,9);
	decoded->access.address=mode==MEMORY_POST_INDEX?base:base+offset;
	decoded->writeback=mode==MEMORY_POST_INDEX||mode==MEMORY_PRE_INDEX;
	decoded->writeback_value=base+offset;
	return 0;
}

static int decode_structure(const cpu_context_aarch64*frame,uint32_t instruction,memory_instruction*decoded){
	bool wide=!!(instruction&UINT32_C(0x40000000));
	bool indexed=!!(instruction&UINT32_C(0x00800000));
	unsigned size=(instruction>>10)&3U,index=(instruction>>16)&ARM64_MEMORY_REGISTER_MASK;
	if(!indexed&&index)return ENOSYS;
	decoded->structure=decoded->vector=true;
	decoded->vector_size=wide?16:8;
	decoded->access.write=!(instruction&ARM64_MEMORY_LOAD_BIT);
	if((instruction&MEMORY_STRUCTURE_MASK)==MEMORY_STRUCTURE_MULTIPLE){
		if(instruction&ARM64_MEMORY_REGISTER_OFFSET_BIT)return ENOSYS;
		switch((instruction>>12)&15U){
			case MEMORY_INTERLEAVE_FOUR:decoded->count=decoded->fields=4;break;
			case MEMORY_CONSECUTIVE_FOUR:decoded->count=4,decoded->fields=1;break;
			case MEMORY_INTERLEAVE_THREE:decoded->count=decoded->fields=3;break;
			case MEMORY_CONSECUTIVE_THREE:decoded->count=3,decoded->fields=1;break;
			case MEMORY_CONSECUTIVE_ONE:decoded->count=decoded->fields=1;break;
			case MEMORY_INTERLEAVE_TWO:decoded->count=decoded->fields=2;break;
			case MEMORY_CONSECUTIVE_TWO:decoded->count=2,decoded->fields=1;break;
			default:return ENOSYS;
		}
		if(!wide&&size==3&&decoded->fields>1)return ENOSYS;
		decoded->access.element_size=1U<<size;
		decoded->access.size=decoded->count*decoded->vector_size;
	}else{
		unsigned opcode=(instruction>>13)&7U,selector=(instruction>>12)&1U,scale=opcode>>1;
		decoded->single_lane=true;
		decoded->count=(((opcode&1U)<<1)|((instruction>>21)&1U))+1;
		decoded->fields=decoded->count;
		switch(scale){
			case 3:
				if(decoded->access.write||selector)return ENOSYS;
				scale=size;
				decoded->replicate=true;
				break;
			case 0:decoded->lane=((unsigned)wide<<3)|(selector<<2)|size;break;
			case 1:
				if(size&1U)return ENOSYS;
				decoded->lane=((unsigned)wide<<2)|(selector<<1)|(size>>1);
				break;
			case 2:
				if(size&2U)return ENOSYS;
				if(!(size&1U))decoded->lane=((unsigned)wide<<1)|selector;
				else{
					if(selector)return ENOSYS;
					scale=3;
					decoded->lane=wide?1:0;
				}
				break;
		}
		decoded->access.element_size=1U<<scale;
		decoded->access.size=decoded->count*decoded->access.element_size;
	}
	decoded->access.address=base_register(frame,decoded->base);
	decoded->writeback=indexed;
	decoded->writeback_value=decoded->access.address+(index==ARM64_MEMORY_SP?decoded->access.size:data_register(frame,index));
	return 0;
}

static void structure_values(memory_instruction*decoded,cpu_context_aarch64*frame,uint8_t*data,bool load){
	unsigned bytes=decoded->access.element_size;
	if(load&&(!decoded->single_lane||decoded->replicate))for(unsigned i=0;i<decoded->count;i++){
		unsigned reg=(decoded->first+i)&ARM64_MEMORY_REGISTER_MASK;
		memset(frame->vregs+reg*2,0,16);
	}
	if(decoded->single_lane){
		for(unsigned field=0;field<decoded->fields;field++){
			unsigned reg=(decoded->first+field)&ARM64_MEMORY_REGISTER_MASK;
			uint8_t*vector=(uint8_t*)(frame->vregs+reg*2);
			if(decoded->replicate){
				for(unsigned lane=0;lane<decoded->vector_size/bytes;lane++)memcpy(vector+lane*bytes,data+field*bytes,bytes);
			}else if(load)memcpy(vector+decoded->lane*bytes,data+field*bytes,bytes);
			else memcpy(data+field*bytes,vector+decoded->lane*bytes,bytes);
		}
		return;
	}
	unsigned offset=0;
	for(unsigned repeat=0;repeat<decoded->count/decoded->fields;repeat++){
		for(unsigned lane=0;lane<decoded->vector_size/bytes;lane++)for(unsigned field=0;field<decoded->fields;field++){
			unsigned reg=(decoded->first+repeat*decoded->fields+field)&ARM64_MEMORY_REGISTER_MASK;
			uint8_t*vector=(uint8_t*)(frame->vregs+reg*2)+lane*bytes;
			if(load)memcpy(vector,data+offset,bytes);
			else memcpy(data+offset,vector,bytes);
			offset+=bytes;
		}
	}
}

static int decode(const cpu_context_aarch64*frame,uint32_t instruction,memory_instruction*decoded){
	memset(decoded,0,sizeof(*decoded));
	decoded->first=instruction&ARM64_MEMORY_REGISTER_MASK;
	decoded->base=(instruction>>5)&ARM64_MEMORY_REGISTER_MASK;
	decoded->vector=!!(instruction&ARM64_MEMORY_VECTOR_BIT);
	decoded->count=1;
	decoded->access.sp_base=decoded->base==ARM64_MEMORY_SP;
	int error;
	uint32_t structure=instruction&MEMORY_STRUCTURE_MASK;
	if(structure==MEMORY_STRUCTURE_MULTIPLE||structure==MEMORY_STRUCTURE_LANE)error=decode_structure(frame,instruction,decoded);
	else if((instruction&MEMORY_ORDERED_MASK)==MEMORY_ORDERED){
		unsigned size=instruction>>30;
		decoded->access.element_size=1U<<size;
		decoded->destination_size=size==3?8:4;
		decoded->access.write=!(instruction&ARM64_MEMORY_LOAD_BIT);
		decoded->access.order=decoded->access.write?ARM64_MEMORY_RELEASE:ARM64_MEMORY_ACQUIRE;
		decoded->access.address=base_register(frame,decoded->base);
		error=0;
	}else if((instruction&MEMORY_PAIR_MASK)==MEMORY_PAIR)error=decode_pair(frame,instruction,decoded);
	else switch(instruction&MEMORY_SINGLE_MASK){
		case MEMORY_LITERAL:error=decode_literal(frame,instruction,decoded);break;
		case MEMORY_UNSCALED:case MEMORY_UNSIGNED:error=decode_single(frame,instruction,decoded);break;
		default:return ENOSYS;
	}
	if(error)return error;
	bool overlap=decoded->base==decoded->first||(decoded->count==2&&decoded->base==decoded->second);
	if(decoded->writeback&&!decoded->vector&&decoded->base!=ARM64_MEMORY_SP&&overlap)return ENOSYS;
	if(!decoded->structure)decoded->access.size=decoded->count*decoded->access.element_size;
	return 0;
}

int arm64_emulate_load_store(
	cpu_context_aarch64*frame,uint32_t instruction,
	arm64_emulated_memory_transfer transfer,void*context
){
	if(!frame||!transfer)return EINVAL;
	memory_instruction decoded;
	int error=decode(frame,instruction,&decoded);
	if(error)return error;
	uint64_t words[8]={0};
	decoded.access.data=words;
	if(decoded.access.write&&decoded.structure)structure_values(&decoded,frame,(uint8_t*)words,false);
	else if(decoded.access.write){
		for(unsigned i=0;i<decoded.count;i++){
			unsigned reg=i?decoded.second:decoded.first;
			void*data=(uint8_t*)words+i*decoded.access.element_size;
			if(decoded.vector)memcpy(data,frame->vregs+reg*2,decoded.access.element_size);
			else{
				uint64_t value=data_register(frame,reg);
				memcpy(data,&value,decoded.access.element_size);
			}
		}
	}
	if(!decoded.prefetch){
		if(decoded.access.order==ARM64_MEMORY_RELEASE)__atomic_thread_fence(__ATOMIC_RELEASE);
		if((error=transfer(context,&decoded.access)))return error;
		if(decoded.access.order==ARM64_MEMORY_ACQUIRE)__atomic_thread_fence(__ATOMIC_ACQUIRE);
	}
	if(!decoded.access.write&&decoded.structure)structure_values(&decoded,frame,(uint8_t*)words,true);
	else if(!decoded.access.write&&!decoded.prefetch)for(unsigned i=0;i<decoded.count;i++){
		unsigned reg=i?decoded.second:decoded.first;
		const void*data=(const uint8_t*)words+i*decoded.access.element_size;
		if(decoded.vector){
			memset(frame->vregs+reg*2,0,16);
			memcpy(frame->vregs+reg*2,data,decoded.access.element_size);
		}else if(reg!=ARM64_MEMORY_SP){
			uint64_t value=0;
			memcpy(&value,data,decoded.access.element_size);
			if(decoded.signed_load)value=sign_extend(value,decoded.access.element_size*8);
			if(decoded.destination_size==4)value=(uint32_t)value;
			frame->gregs[reg]=value;
		}
	}
	if(decoded.writeback){
		if(decoded.base==ARM64_MEMORY_SP)frame->sp=decoded.writeback_value;
		else frame->gregs[decoded.base]=decoded.writeback_value;
	}
	frame->elr+=sizeof(instruction);
	return 0;
}
