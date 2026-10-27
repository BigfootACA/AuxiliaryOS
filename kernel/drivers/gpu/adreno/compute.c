/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"compute.h"

typedef struct cs_emitter{uint32_t words[ADRENO_COMPUTE_WORDS];unsigned count;}cs_emitter;
static void emit(cs_emitter*out,uint32_t value){out->words[out->count++]=value;}
static void reg(cs_emitter*out,uint32_t address,uint32_t value){
	emit(out,adreno_pkt4(address,1));emit(out,value);
}
static void event(cs_emitter*out,uint32_t value){
	emit(out,adreno_pkt7(AD_CP_EVENT,1));emit(out,value);
}
static void constants(cs_emitter*out,unsigned base,const uint32_t*values,unsigned count){
	emit(out,adreno_pkt7(0x34U,3+count));
	emit(out,base|(1U<<14)|(13U<<18)|((count/4U)<<22));
	emit(out,0);emit(out,0);
	for(unsigned i=0;i<count;i++)emit(out,values[i]);
}

int adreno_compute_emit_grid_cached(const adreno_shader*shader,uint64_t address,
	const uint32_t params[16],unsigned groups_x,unsigned groups_y,unsigned groups_z,
	uint32_t*words,unsigned capacity,unsigned*count,adreno_compute_state*state){
	cs_emitter out={0};
	if(!shader||!params||!words||!count)return EINVAL;
	*count=0;
	if(!shader->code||!shader->size||(address&127U)||address>UINT64_MAX-shader->size||
		!shader->instrlen||shader->instrlen>0x3fffU||shader->size<(uint64_t)shader->instrlen*128U||
		!shader->preload||shader->preload>127U||shader->preload>shader->instrlen||
		shader->constlen<4U||shader->constlen>128U||!shader->fullregs||shader->fullregs>63U||
		shader->halfregs>63U||shader->branchstack>15U||shader->workgroup>252U||shader->localid>252U||
		shader->constant_base<4U||shader->constant_base>128U||shader->constant_count>128U||(shader->constant_count&3U)||
		shader->constant_base+shader->constant_count/4U>shader->constlen||
		(shader->constant_count&&!shader->constants)||!groups_x||!groups_y||
		groups_x>65535U||groups_y>65535U||!groups_z||groups_z>65535U||!shader->local_x||!shader->local_y||
		shader->local_x>64U||shader->local_y>64U||shader->local_x*shader->local_y!=64U)return EINVAL;
	bool cached=state&&state->shader==shader&&state->address==address;
	if(!cached){
		emit(&out,adreno_pkt7(AD_CP_THREAD,1));emit(&out,BIT(27)|1U);
		event(&out,0x32U);
	}
	event(&out,0x33U);
	emit(&out,adreno_pkt7(AD_CP_WAIT_IDLE,0));
	if(!cached){
		reg(&out,0xab00U,5U);
		reg(&out,0xab1fU,0x3fU);
		reg(&out,0xa9cdU,0x100U|((shader->constlen+3U)/4U));
		reg(&out,0xa9bbU,0x100U);
		reg(&out,0xa9bcU,shader->instrlen);
		reg(&out,0xa9b0U,(shader->halfregs<<1)|(shader->fullregs<<7)|(shader->branchstack<<13)|
			(shader->early?BIT(23):0U)|(shader->merged?BIT(31):0U));
		reg(&out,0xa9b1U,1U);
		reg(&out,0xa9c6U,0U);
		reg(&out,0xa9c8U,0xfcfcfcfcU);reg(&out,0xa9c9U,0xfcfcfcfcU);
		reg(&out,0xa9caU,0xfcfcfcfcU);reg(&out,0xa9cbU,0xfc00U);
		reg(&out,0xa9c2U,shader->workgroup|0xfcfc00U|(shader->localid<<24));
		reg(&out,0xa9c3U,0xfcU);
		emit(&out,adreno_pkt4(0xa9b4U,2));emit(&out,address);emit(&out,address>>32);
		emit(&out,adreno_pkt7(0x34U,3));
		emit(&out,(2U<<16)|(13U<<18)|(shader->preload<<22));
		emit(&out,address);emit(&out,address>>32);
	}
	constants(&out,0,params,16);
	if(!cached&&shader->constant_count)constants(&out,shader->constant_base,shader->constants,shader->constant_count);
	emit(&out,adreno_pkt7(0x65U,1));emit(&out,8U);
	emit(&out,adreno_pkt4(0xa9d4U,12));
	uint32_t local=((shader->local_x-1U)<<2)|((shader->local_y-1U)<<12);
	emit(&out,3U|local);
	emit(&out,groups_x*shader->local_x);emit(&out,0);
	emit(&out,groups_y*shader->local_y);emit(&out,0);
	emit(&out,groups_z);emit(&out,0);
	emit(&out,0x0c4008fcU);
	emit(&out,1U);emit(&out,1U);emit(&out,1U);
	emit(&out,local);
	emit(&out,adreno_pkt7(0x33U,4));
	emit(&out,0);emit(&out,groups_x);emit(&out,groups_y);emit(&out,groups_z);
	emit(&out,adreno_pkt7(AD_CP_WAIT_IDLE,0));
	event(&out,0x32U);
	emit(&out,adreno_pkt7(AD_CP_WAIT_IDLE,0));
	if(out.count>capacity)return ENOSPC;
	memcpy(words,out.words,out.count*4U);
	*count=out.count;
	if(state)state->shader=shader,state->address=address;
	return 0;
}

int adreno_compute_emit_cached(const adreno_shader*shader,uint64_t address,
	const uint32_t params[16],unsigned groups_x,unsigned groups_y,
	uint32_t*words,unsigned capacity,unsigned*count,adreno_compute_state*state){
	return adreno_compute_emit_grid_cached(shader,address,params,groups_x,groups_y,1,
		words,capacity,count,state);
}

int adreno_compute_emit(const adreno_shader*shader,uint64_t address,
	const uint32_t params[16],unsigned groups_x,unsigned groups_y,
	uint32_t*words,unsigned capacity,unsigned*count){
	return adreno_compute_emit_cached(shader,address,params,groups_x,groups_y,words,capacity,count,NULL);
}
