/* SPDX-License-Identifier: MIT */
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>
#include"compiler/spirv/nir_spirv.h"
#include"compiler/nir/nir_builder.h"
#include"freedreno/common/freedreno_dev_info.h"
#include"freedreno/ir3/ir3_compiler.h"
#include"freedreno/ir3/ir3_nir.h"

static bool lower_push(nir_builder*b,nir_intrinsic_instr*i,void*data){
	(void)data;
	if(i->intrinsic!=nir_intrinsic_load_push_constant)return false;
	b->cursor=nir_before_instr(&i->instr);
	nir_def*offset=nir_ushr_imm(b,i->src[0].ssa,2),*v;
	if(i->def.bit_size==64){
		nir_def*parts[NIR_MAX_VEC_COMPONENTS];
		for(unsigned n=0;n<i->def.num_components;n++){
			nir_def*pair=nir_load_const_ir3(b,2,32,nir_iadd_imm(b,offset,n*2),
				.base=nir_intrinsic_base(i)/4);
			parts[n]=nir_pack_64_2x32_split(b,nir_channel(b,pair,0),nir_channel(b,pair,1));
		}
		v=nir_vec(b,parts,i->def.num_components);
	}else v=nir_load_const_ir3(b,i->def.num_components,i->def.bit_size,offset,
		.base=nir_intrinsic_base(i)/4);
	nir_def_replace(&i->def,v);
	return true;
}

int main(int argc,char**argv){
	if(argc<3||argc>6)return 2;
	uint64_t chipid=0x44050001U;
	if(argc==4||argc==6){
		char*end;
		errno=0;chipid=strtoull(argv[argc-1],&end,0);
		if(errno||!chipid||*end)return 2;
	}
	if(argc>=5&&(!argv[4][0]||(argv[4][0]>='0'&&argv[4][0]<='9')||
		strspn(argv[4],"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789")!=strlen(argv[4])))return 2;
	FILE*in=fopen(argv[1],"rb");
	if(!in||fseek(in,0,SEEK_END))return 1;
	long size=ftell(in);
	if(size<=0||size%4||fseek(in,0,SEEK_SET))return 1;
	uint32_t*words=malloc(size);
	if(!words||fread(words,1,size,in)!=(size_t)size)return 1;
	fclose(in);
	glsl_type_singleton_init_or_ref();
	struct fd_dev_id id={.chip_id=chipid};
	if(!fd_dev_info_raw(&id))return 2;
	struct ir3_compiler_options copts={.disable_cache=true};
	struct ir3_compiler*c=ir3_compiler_create(NULL,&id,fd_dev_info_raw(&id),&copts);
	struct spirv_to_nir_options sopts={
		.environment=NIR_SPIRV_VULKAN,
		.phys_ssbo_addr_format=nir_address_format_64bit_global,
		.global_addr_format=nir_address_format_64bit_global,
		.push_const_addr_format=nir_address_format_logical,
		.shared_addr_format=nir_address_format_32bit_offset,
	};
	nir_shader*n=spirv_to_nir(words,size/4,NULL,MESA_SHADER_COMPUTE,"main",&sopts,ir3_get_compiler_options(c));
	if(!n)return 1;
	nir_lower_variable_initializers(n,nir_var_function_temp);
	nir_lower_returns(n);
	nir_inline_functions(n);
	nir_remove_non_entrypoints(n);
	nir_opt_copy_prop(n);
	nir_opt_deref(n);
	nir_lower_variable_initializers(n,nir_var_all);
	nir_lower_var_copies(n);
	nir_lower_global_vars_to_local(n);
	nir_lower_vars_to_ssa(n);
	nir_lower_system_values(n);
	struct nir_lower_compute_system_values_options compute={.has_base_workgroup_id=false};
	nir_lower_compute_system_values(n,&compute);
	nir_lower_explicit_io(n,nir_var_mem_push_const,nir_address_format_32bit_offset);
	nir_convert_address_format(n,nir_var_mem_global,nir_address_format_64bit_global,
		nir_address_format_64bit_global_32bit_offset);
	nir_lower_explicit_io(n,nir_var_mem_global,nir_address_format_64bit_global_32bit_offset);
	nir_shader_intrinsics_pass(n,lower_push,nir_metadata_none,NULL);
	nir_shader_gather_info(n,nir_shader_get_entrypoint(n));
	struct ir3_shader_options options={
		.api_wavesize=IR3_SINGLE_ONLY,.real_wavesize=IR3_SINGLE_ONLY,
		.push_consts_type=IR3_PUSH_CONSTS_PER_STAGE,.push_consts_dwords=13,
	};
	ir3_const_alloc(&options.const_allocs,IR3_CONST_ALLOC_PUSH_CONSTS,4,1);
	ir3_finalize_nir(c,&options.nir_options,n);
	struct ir3_shader*s=ir3_shader_from_nir(c,n,&options);
	struct ir3_shader_key key={0};
	struct ir3_shader_variant*v=ir3_shader_get_variant(s,&key,false,true,NULL,NULL);
	if(!v||v->pvtmem_size)return 1;
	FILE*out=fopen(argv[2],"wb");
	if(!out||fwrite(v->bin,1,v->info.size,out)!=v->info.size||fclose(out))return 1;
	if(argc>=5){
		unsigned base=v->const_state->allocs.max_const_offset_vec4;
		unsigned end=base+(v->imm_state.count+3)/4;
		if(end>v->constlen)end=v->constlen;
		if(end<base||v->info.constant_data_offset)return 1;
		unsigned constants=(end-base)*4;
		out=fopen(argv[3],"w");
		if(!out)return 1;
		fprintf(out,"/* SPDX-License-Identifier: LGPL-3.0-or-later */\n");
		fprintf(out,"/* make -f utils/adreno-shaders/Makefile PAINT_TARGET=gen%u */\n",c->gen);
		fprintf(out,"static const uint32_t %s_code[]={\n",argv[4]);
		for(unsigned i=0;i<v->info.size/4;i++){
			fprintf(out,"%s0x%08xU,%s",i%6?"":"\t",v->bin[i],i%6==5?"\n":"");
		}
		fprintf(out,"\n};\nstatic const uint32_t %s_constants[]={\n",argv[4]);
		for(unsigned i=0;i<constants;i++){
			uint32_t value=i<v->imm_state.count?v->imm_state.values[i]:0;
			fprintf(out,"%s0x%08xU,%s",i%6?"":"\t",value,i%6==5?"\n":"");
		}
		if(!constants)fputs("\t0,",out);
		fprintf(out,"\n};\nstatic const adreno_shader %s={\n",argv[4]);
		fprintf(out,"\t.code=%s_code,.size=sizeof(%s_code),\n",argv[4],argv[4]);
		fprintf(out,"\t.constants=%s_constants,.constant_count=%u,.constant_base=%u,\n",argv[4],constants,base);
		fprintf(out,"\t.instrlen=%u,.preload=%u,.constlen=%u,.fullregs=%u,.halfregs=%u,\n",
			v->instrlen,v->instrlen<c->info->props.instr_cache_size?v->instrlen:c->info->props.instr_cache_size,
			v->constlen,v->info.max_reg+1,v->info.max_half_reg+1);
		fprintf(out,"\t.local_x=%u,.local_y=%u,\n",n->info.workgroup_size[0],n->info.workgroup_size[1]);
		fprintf(out,"\t.isa=%u,\n",c->gen==8?0:c->gen);
		fprintf(out,"\t.branchstack=%u,.workgroup=%u,.localid=%u,.merged=%u,.early=%u,\n};\n",
			ir3_shader_branchstack_hw(v),ir3_find_sysval_regid(v,SYSTEM_VALUE_WORKGROUP_ID),
			ir3_find_sysval_regid(v,SYSTEM_VALUE_LOCAL_INVOCATION_ID),v->mergedregs,v->early_preamble);
		if(ferror(out)||fclose(out))return 1;
	}
	fprintf(stderr,"shader=%s size=%u instr=%u full=%d half=%d const=%u branch=%u wgid=%u localid=%u\n",
		argv[1],v->info.size,v->instrlen,v->info.max_reg,v->info.max_half_reg,v->constlen,
		ir3_shader_branchstack_hw(v),ir3_find_sysval_regid(v,SYSTEM_VALUE_WORKGROUP_ID),
		ir3_find_sysval_regid(v,SYSTEM_VALUE_LOCAL_INVOCATION_ID));
	fprintf(stderr,"data_offset=%u imm=%u imm_base=%u cache=%u merged=%u early=%u\n",
		v->info.constant_data_offset,v->imm_state.count,v->const_state->allocs.max_const_offset_vec4,
		c->info->props.instr_cache_size,v->mergedregs,v->early_preamble);
	if(argc<=4&&v->disasm_info.disasm)fputs(v->disasm_info.disasm,stderr);
	ir3_shader_destroy(s);
	ir3_compiler_destroy(c);
	glsl_type_singleton_decref();
	free(words);
	return 0;
}
