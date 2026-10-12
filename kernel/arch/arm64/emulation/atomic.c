/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<arch/arm64/emulated-atomic.h>
#include<errno.h>
#include<string.h>

#define ATOMIC_REGISTER_MASK 31U
#define ATOMIC_SEQUENCE_LIMIT 16U

typedef enum atomic_encoding{
	ATOMIC_LSE_MASK=0x3f200c00,
	ATOMIC_LSE=0x38200000,
	ATOMIC_CAS_MASK=0x3fa07c00,
	ATOMIC_CAS=0x08a07c00,
	ATOMIC_CASP_MASK=0xbfa07c00,
	ATOMIC_CASP=0x08207c00,
	ATOMIC_EXCLUSIVE_MASK=0x3f800000,
	ATOMIC_EXCLUSIVE=0x08000000,
}atomic_encoding;

typedef enum register_encoding{
	REGISTER_NOP=0xd503201f,
	REGISTER_ADD_SHIFTED_MASK=0x1f200000,
	REGISTER_ADD_SHIFTED=0x0b000000,
	REGISTER_IMMEDIATE_MASK=0x1f000000,
	REGISTER_ADD_IMMEDIATE=0x11000000,
	REGISTER_LOGICAL_SHIFTED=0x0a000000,
	REGISTER_ADD_IMMEDIATE_UNSUPPORTED=0x20800000,
}register_encoding;

typedef enum atomic_operation{
	ATOMIC_ADD,ATOMIC_CLEAR,ATOMIC_EOR,ATOMIC_SET,
	ATOMIC_SIGNED_MAX,ATOMIC_SIGNED_MIN,ATOMIC_UNSIGNED_MAX,ATOMIC_UNSIGNED_MIN,ATOMIC_SWAP,
}atomic_operation;

typedef struct exclusive_instruction{
	unsigned size,first,second,base,status;
	bool load,pair,ordered;
}exclusive_instruction;

bool arm64_atomic_instruction_candidate(uint32_t instruction){
	return (instruction&ATOMIC_LSE_MASK)==ATOMIC_LSE||(instruction&ATOMIC_CAS_MASK)==ATOMIC_CAS||
		(instruction&ATOMIC_CASP_MASK)==ATOMIC_CASP||(instruction&ATOMIC_EXCLUSIVE_MASK)==ATOMIC_EXCLUSIVE;
}

static uint64_t value(const cpu_context_aarch64*frame,unsigned reg){
	return reg==ATOMIC_REGISTER_MASK?0:frame->gregs[reg];
}

static uint64_t address(const cpu_context_aarch64*frame,unsigned reg){
	return reg==ATOMIC_REGISTER_MASK?frame->sp:frame->gregs[reg];
}

static void publish(cpu_context_aarch64*frame,unsigned reg,uint64_t data,unsigned bytes){
	if(reg!=ATOMIC_REGISTER_MASK)frame->gregs[reg]=bytes<8?(uint32_t)data:data;
}

static uint64_t width_mask(unsigned bytes){
	return bytes==8?UINT64_MAX:(UINT64_C(1)<<(bytes*8))-1;
}

static int64_t signed_value(uint64_t data,unsigned bytes){
	unsigned shift=64-bytes*8;
	return (int64_t)(data<<shift)>>shift;
}

static uint64_t result(atomic_operation operation,uint64_t old,uint64_t operand,unsigned bytes){
	uint64_t mask=width_mask(bytes);
	old&=mask,operand&=mask;
	switch(operation){
		case ATOMIC_ADD:return (old+operand)&mask;
		case ATOMIC_CLEAR:return old&~operand;
		case ATOMIC_EOR:return old^operand;
		case ATOMIC_SET:return old|operand;
		case ATOMIC_SIGNED_MAX:return signed_value(old,bytes)>signed_value(operand,bytes)?old:operand;
		case ATOMIC_SIGNED_MIN:return signed_value(old,bytes)<signed_value(operand,bytes)?old:operand;
		case ATOMIC_UNSIGNED_MAX:return old>operand?old:operand;
		case ATOMIC_UNSIGNED_MIN:return old<operand?old:operand;
		case ATOMIC_SWAP:return operand;
	}
	return 0;
}

static int compare(
	const arm64_emulated_atomic_ops*ops,void*context,arm64_emulated_memory_access*access,
	void*expected,const void*desired,bool release,bool acquire,bool*exchanged
){
	access->write=true;
	if(release)__atomic_thread_fence(__ATOMIC_RELEASE);
	int error=ops->compare_exchange(context,access,expected,desired,exchanged);
	if(!error&&acquire)__atomic_thread_fence(__ATOMIC_ACQUIRE);
	return error;
}

static int lse(cpu_context_aarch64*frame,uint32_t instruction,const arm64_emulated_atomic_ops*ops,void*context){
	unsigned source=(instruction>>16)&ATOMIC_REGISTER_MASK,target=instruction&ATOMIC_REGISTER_MASK;
	unsigned base=(instruction>>5)&ATOMIC_REGISTER_MASK,bytes=1U<<(instruction>>30);
	atomic_operation operation=(instruction>>12)&15U;
	if(operation>ATOMIC_SWAP)return ENOSYS;
	uint64_t old=0,operand=value(frame,source)&width_mask(bytes);
	arm64_emulated_memory_access access={
		.address=address(frame,base),
		.data=&old,
		.size=bytes,
		.element_size=bytes,
		.sp_base=base==ATOMIC_REGISTER_MASK,
	};
	int error=ops->read(context,&access,true);
	if(error)return error;
	bool acquire=!!(instruction&(UINT32_C(1)<<23))&&target!=ATOMIC_REGISTER_MASK;
	bool release=!!(instruction&(UINT32_C(1)<<22));
	for(;;){
		uint64_t desired=result(operation,old,operand,bytes);
		bool exchanged=false;
		error=compare(ops,context,&access,&old,&desired,release,acquire,&exchanged);
		if(error)return error;
		if(exchanged)break;
	}
	publish(frame,target,old,bytes);
	frame->elr+=4;
	return 0;
}

static int cas(cpu_context_aarch64*frame,uint32_t instruction,const arm64_emulated_atomic_ops*ops,void*context,bool pair){
	unsigned source=(instruction>>16)&ATOMIC_REGISTER_MASK,target=instruction&ATOMIC_REGISTER_MASK;
	unsigned base=(instruction>>5)&ATOMIC_REGISTER_MASK,bytes=pair?(4U<<((instruction>>30)&1U)):(1U<<(instruction>>30));
	if(pair&&((source|target)&1U))return ENOSYS;
	uint64_t expected[2]={0},desired[2]={0};
	for(unsigned i=0;i<(pair?2U:1U);i++){
		uint64_t before=value(frame,source+i),after=value(frame,target+i);
		memcpy((uint8_t*)expected+i*bytes,&before,bytes);
		memcpy((uint8_t*)desired+i*bytes,&after,bytes);
	}
	arm64_emulated_memory_access access={
		.address=address(frame,base),
		.size=bytes*(pair?2U:1U),
		.element_size=bytes,
		.sp_base=base==ATOMIC_REGISTER_MASK,
	};
	bool exchanged=false,acquire=!!(instruction&(UINT32_C(1)<<22)),release=!!(instruction&(UINT32_C(1)<<15));
	int error=compare(ops,context,&access,expected,desired,release,acquire,&exchanged);
	if(error)return error;
	for(unsigned i=0;i<(pair?2U:1U);i++){
		uint64_t old=0;
		memcpy(&old,(uint8_t*)expected+i*bytes,bytes);
		publish(frame,source+i,old,bytes);
	}
	frame->elr+=4;
	return 0;
}

static int exclusive_decode(uint32_t instruction,exclusive_instruction*decoded){
	if((instruction&ATOMIC_EXCLUSIVE_MASK)!=ATOMIC_EXCLUSIVE)return ENOSYS;
	*decoded=(exclusive_instruction){
		.size=1U<<(instruction>>30),
		.first=instruction&ATOMIC_REGISTER_MASK,
		.second=(instruction>>10)&ATOMIC_REGISTER_MASK,
		.base=(instruction>>5)&ATOMIC_REGISTER_MASK,
		.status=(instruction>>16)&ATOMIC_REGISTER_MASK,
		.load=!!(instruction&(UINT32_C(1)<<22)),
		.pair=!!(instruction&(UINT32_C(1)<<21)),
		.ordered=!!(instruction&(UINT32_C(1)<<15)),
	};
	if(decoded->load&&decoded->status!=ATOMIC_REGISTER_MASK)return ENOSYS;
	if(decoded->pair){
		if(decoded->size<4||(decoded->load&&decoded->first==decoded->second))return ENOSYS;
	}else if(decoded->second!=ATOMIC_REGISTER_MASK)return ENOSYS;
	if(!decoded->load&&decoded->status!=ATOMIC_REGISTER_MASK){
		if(decoded->status==decoded->base||decoded->status==decoded->first)return ENOSYS;
		if(decoded->pair&&decoded->status==decoded->second)return ENOSYS;
	}
	return 0;
}

/* Only register instructions without flags, branches, memory accesses or
 * system side effects are admitted. Validate the complete sequence before
 * reading any data; unsupported sequences never publish a partial register. */
static int register_instruction(cpu_context_aarch64*frame,uint32_t instruction){
	bool wide=!!(instruction&(UINT32_C(1)<<31));
	unsigned target=instruction&ATOMIC_REGISTER_MASK,first=(instruction>>5)&ATOMIC_REGISTER_MASK;
	unsigned second=(instruction>>16)&ATOMIC_REGISTER_MASK,bits=wide?64:32;
	uint64_t mask=wide?UINT64_MAX:UINT32_MAX,left=value(frame,first)&mask,right=value(frame,second)&mask,data;
	if(instruction==REGISTER_NOP)return 0;
	if((instruction&REGISTER_ADD_SHIFTED_MASK)==REGISTER_ADD_SHIFTED){
		if(instruction&(UINT32_C(1)<<29))return ENOSYS;
		unsigned shift=(instruction>>22)&3U,count=(instruction>>10)&63U;
		if(count>=bits||shift==3)return ENOSYS;
		if(shift==0)right=(right<<count)&mask;
		else if(shift==1)right>>=count;
		else right=(uint64_t)(signed_value(right,wide?8:4)>>count)&mask;
		data=instruction&(UINT32_C(1)<<30)?left-right:left+right;
	}else if((instruction&REGISTER_IMMEDIATE_MASK)==REGISTER_ADD_IMMEDIATE){
		if(instruction&REGISTER_ADD_IMMEDIATE_UNSUPPORTED)return ENOSYS;
		left=address(frame,first)&mask;
		right=(instruction>>10)&4095U;
		if(instruction&(UINT32_C(1)<<22))right<<=12;
		data=instruction&(UINT32_C(1)<<30)?left-right:left+right;
		if(target==ATOMIC_REGISTER_MASK){
			frame->sp=data&mask;
			return 0;
		}
	}else if((instruction&REGISTER_IMMEDIATE_MASK)==REGISTER_LOGICAL_SHIFTED){
		unsigned operation=(instruction>>29)&3U,shift=(instruction>>22)&3U,count=(instruction>>10)&63U;
		if(operation==3||count>=bits)return ENOSYS;
		if(shift==0)right=(right<<count)&mask;
		else if(shift==1)right>>=count;
		else if(shift==2)right=(uint64_t)(signed_value(right,wide?8:4)>>count)&mask;
		else if(count)right=((right>>count)|(right<<(bits-count)))&mask;
		if(instruction&(UINT32_C(1)<<21))right=(~right)&mask;
		data=operation==0?left&right:operation==1?left|right:left^right;
	}else return ENOSYS;
	publish(frame,target,data&mask,wide?8:4);
	return 0;
}

static int exclusive(cpu_context_aarch64*frame,uint32_t instruction,const arm64_emulated_atomic_ops*ops,void*context){
	exclusive_instruction load,store;
	int error=exclusive_decode(instruction,&load);
	if(error||!load.load)return ENOSYS;
	uint32_t sequence[ATOMIC_SEQUENCE_LIMIT];
	unsigned count=0;
	cpu_context_aarch64 candidate=*frame;
	for(;count<ATOMIC_SEQUENCE_LIMIT;count++){
		if(frame->elr>UINT64_MAX-(count+1)*4)return EFAULT;
		error=ops->fetch(context,frame->elr+(count+1)*4,sequence+count);
		if(error)return error;
		if(!exclusive_decode(sequence[count],&store)&&!store.load)break;
		if((error=register_instruction(&candidate,sequence[count])))return error;
	}
	if(count==ATOMIC_SEQUENCE_LIMIT||store.pair!=load.pair||store.size!=load.size)return ENOSYS;
	uint64_t expected[2]={0},desired[2]={0};
	arm64_emulated_memory_access access={
		.address=address(frame,load.base),
		.data=expected,
		.size=load.size*(load.pair?2U:1U),
		.element_size=load.size,
		.order=load.ordered?ARM64_MEMORY_ACQUIRE:ARM64_MEMORY_RELAXED,
		.sp_base=load.base==ATOMIC_REGISTER_MASK,
	};
	if((error=ops->read(context,&access,false)))return error;
	candidate=*frame;
	for(unsigned i=0;i<(load.pair?2U:1U);i++){
		uint64_t old=0;
		memcpy(&old,(uint8_t*)expected+i*load.size,load.size);
		publish(&candidate,i?load.second:load.first,old,load.size);
	}
	for(unsigned i=0;i<count;i++)if((error=register_instruction(&candidate,sequence[i])))return error;
	if(address(&candidate,store.base)!=access.address)return ENOSYS;
	access.sp_base=store.base==ATOMIC_REGISTER_MASK;
	for(unsigned i=0;i<(store.pair?2U:1U);i++){
		uint64_t next=value(&candidate,i?store.second:store.first);
		memcpy((uint8_t*)desired+i*store.size,&next,store.size);
	}
	bool exchanged=false;
	/* Keep the LDXR values even if CAS updates expected after interference.
	 * Only its result determines STXR status; retry branches run in the guest. */
	uint64_t compared[2];
	memcpy(compared,expected,sizeof(compared));
	error=compare(ops,context,&access,compared,desired,store.ordered,load.ordered,&exchanged);
	if(error){
		if(error==EFAULT){
			candidate.elr=frame->elr+(count+1)*4;
			*frame=candidate;
		}
		return error;
	}
	publish(&candidate,store.status,exchanged?0:1,4);
	candidate.elr=frame->elr+(count+2)*4;
	*frame=candidate;
	return 0;
}

int arm64_emulate_atomic(
	cpu_context_aarch64*frame,uint32_t instruction,const arm64_emulated_atomic_ops*ops,void*context
){
	if(!frame||!ops||!ops->read||!ops->fetch||!ops->compare_exchange)return EINVAL;
	if((instruction&ATOMIC_LSE_MASK)==ATOMIC_LSE)return lse(frame,instruction,ops,context);
	if((instruction&ATOMIC_CAS_MASK)==ATOMIC_CAS)return cas(frame,instruction,ops,context,false);
	if((instruction&ATOMIC_CASP_MASK)==ATOMIC_CASP)return cas(frame,instruction,ops,context,true);
	return exclusive(frame,instruction,ops,context);
}
