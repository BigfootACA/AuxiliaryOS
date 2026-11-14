/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/gpu/adreno/a6xx.h"
#include<kernel/mm/fault.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>
#include<libfdt.h>
#include<kernel/core/of.h>

typedef struct model{
	adreno_exec exec;
	adreno_exec_config cfg;
	uint32_t*regs,*pdc;
	unsigned power,writes,bad,commands,boot_commands,ack_mode,secure_calls,cp_starts;
	unsigned zap_loads,zap_kept,zap_stops,blits,halts,resets,wakes;
	bool reject_secure,allow_release,stall_halt,stall_oob,rsc_hidden;
	bool gen7;
	uint64_t time;
}model;
static unsigned passed,failed;
static bool check(bool good,const char*name){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",name);}
	return good;
}
static int power(void*context,bool on){
	model*m=context;
	m->power=on;
	if(on){
		m->regs[AD_CP_RPTR]=0U;
		const adreno_block_layout*layout=m->cfg.info->block;
		for(unsigned i=0;i<layout->tcs_count;i++)
			m->regs[m->cfg.rscc+0x346U+i*0xa8U+layout->tcs_offset]=1U;
	}
	return 0;
}
static int secure(void*context){
	model*m=context;
	if(!m->power||!m->exec.firmware_started||!m->exec.oob||m->regs[A6_GMU_POWER]&BIT(6)){
		m->bad++;return EHOSTDOWN;
	}
	m->secure_calls++;
	return m->reject_secure?EACCES:0;
}
static int zap(void*context,bool on){
	model*m=context;
	if(!on){
		m->zap_stops++;
		if(m->power||!m->allow_release){m->bad++;return EPERM;}
	}else if(m->exec.zap_on)m->zap_kept++;
	else m->zap_loads++;
	return 0;
}
static int reset(void*context){
	model*m=context;
	if(m->regs[AD_GMU_RESET]!=1U)m->bad++;
	m->resets++;
	return 0;
}
static int noop(void*context){(void)context;return 0;}
static uint64_t now(void*context){return ((model*)context)->time;}
static void progress(void*context){((model*)context)->time++;}
static void hfi(model*m){
	uint32_t request[192],response[4];
	unsigned count=0,id;
	adreno_hfi_queue*queue=&m->exec.hfi.queues[1];
	if(adreno_hfi_queue_read(&m->exec.hfi.queues[0],request,ARRAY_SIZE(request),&count)){
		m->bad++;return;
	}
	id=request[0]&255U;
	const unsigned ids[]={4U,3U,11U,14U,10U,30U},sizes[]={59U,160U,4U,2U,1U,4U};
	if(!m->gen7&&m->boot_commands==2U)m->boot_commands++;
	if(m->boot_commands<ARRAY_SIZE(ids)){
		unsigned index=m->boot_commands++;
		if(id!=ids[index]||count!=sizes[index])m->bad++;
		if(id==4U){
			if(request[1]!=m->cfg.gx_count||request[2]!=m->cfg.cx_count)m->bad++;
			for(unsigned i=0;i<16U;i++){
				bool used=i<m->cfg.gx_count;
				if(request[3U+3U*i]!=(used?m->cfg.gx[i].vote:0U)||
					request[4U+3U*i]!=(used?UINT32_MAX:0U)||
					request[5U+3U*i]!=(used?m->cfg.gx[i].khz:0U))m->bad++;
			}
			for(unsigned i=0;i<4U;i++){
				bool used=i<m->cfg.cx_count;
				if(request[51U+2U*i]!=(used?m->cfg.cx[i].vote:0U)||
					request[52U+2U*i]!=(used?m->cfg.cx[i].khz:0U))m->bad++;
			}
		}
		if(id==3U&&(request[1]!=1U||request[2]!=1U||request[3]!=3U||request[4]!=1U||
			request[5]!=1U||request[6]!=0x5003cU||request[12]!=0x40000000U||
			request[18]!=0x60000001U||request[24]!=0x50004U||request[25]!=0x50000U||
			request[26]!=0x500acU||request[32]!=0x40000000U||
			request[33]!=0x40000000U||request[34]!=0x40000000U))m->bad++;
		if(id==14U&&request[1])m->bad++;
		if(id==11U&&(request[1]!=9U||request[2]||request[3]))m->bad++;
	}else if(id!=30U&&id!=33U)m->bad++;
	if(id==30U&&(count!=4U||request[1]!=1U||request[2]<1U||request[2]>2U||request[3]))m->bad++;
	if(id==33U&&(count!=3U||request[1]||request[2]||m->regs[0x1f840U]))m->bad++;
	m->commands++;
	if(m->ack_mode==3U)return;
	response[0]=(4U<<8)|((m->ack_mode==1U?2U:1U)<<16)|126U;
	response[1]=request[0]^(m->ack_mode==2U?BIT(8):0U);
	response[2]=m->ack_mode==4U?1U:0U;
	response[3]=0U;
	for(unsigned i=0;i<ARRAY_SIZE(response);i++)
		queue->data[(queue->header->write_index+i)%queue->header->size]=response[i];
	queue->header->write_index=(queue->header->write_index+4U)%queue->header->size;
}
static void ring(model*m,uint32_t target){
	uint32_t*words=m->cfg.ring.cpu;
	unsigned ptr=m->regs[AD_CP_RPTR],size=m->cfg.ring.size/4U,budget=size;
	while(ptr!=target&&budget--){
		uint32_t header=words[ptr];
		unsigned type=header>>28,count=type==4U?header&0x7fU:header&0x3fffU;
		unsigned op=(header>>16)&0x7fU,reg=(header>>8)&0x3ffffU;
		ptr=(ptr+1U)%size;
		if(count>(target+size-ptr)%size){m->bad++;break;}
		if(type==4U){
			if(reg+count>0x100000U/4U){m->bad++;break;}
			for(unsigned i=0;i<count;i++)m->regs[reg+i]=words[(ptr+i)%size];
		}else if(type!=7U){m->bad++;break;}
		if(type==7U&&op==0x21U)m->bad++;
		if(type==7U&&op==AD_CP_BLIT){
			if((!m->gen7&&m->regs[0x8e04U]!=0x100000U)||m->regs[0x8e07U]!=m->cfg.info->ccu_cntl||
				m->regs[0x8c19U]!=1U)m->bad++;
			if(m->gen7&&(m->regs[0xa9bfU]!=(0x30U<<3|15U<<12)||m->regs[0xacc0U]))m->bad++;
			m->blits++;
		}
		if(type==7U&&op==AD_CP_EVENT&&count==4U){
			uint64_t address=words[(ptr+1U)%size]|((uint64_t)words[(ptr+2U)%size]<<32);
			uint32_t event=m->gen7?AD_EVENT_CACHE_CLEAN|BIT(27)|BIT(31):4U|BIT(31);
			if(address==m->cfg.memstore.iova&&words[ptr]==event){
				*(uint32_t*)m->cfg.memstore.cpu=words[(ptr+3U)%size];
				m->regs[0x201U]|=BIT(20);
			}else if(address!=m->cfg.memstore.iova+16U||
				((words[ptr]&255U)!=4U&&(words[ptr]&255U)!=0x1cU&&(words[ptr]&255U)!=0x1dU))m->bad++;
		}
		ptr=(ptr+count)%size;
	}
	if(!budget)m->bad++;
	m->regs[AD_CP_RPTR]=ptr;
}
static void written(void*context,uint32_t reg,uint32_t value){
	model*m=context;
	m->writes++;
	const adreno_block_layout*layout=m->cfg.info->block;
	if(layout){
		if(reg==m->cfg.rscc+0x12U&&value==layout->hidden)m->rsc_hidden=true;
		else if(!m->rsc_hidden&&(reg==m->cfg.rscc+0x11U||reg==m->cfg.rscc+0x100U||
			reg==m->cfg.rscc+8U||reg==m->cfg.rscc+9U||reg==m->cfg.rscc+0xaU||
			reg==m->cfg.rscc+layout->sequence))m->bad++;
	}
	if(reg==A6_CP_SQE_CNTL&&value==1U)m->cp_starts++;
	if(reg==AD_GMU_RESET&&!value){
		if(m->regs[AD_GMU_ITCM]!=0x11223344U||m->regs[AD_GMU_DTCM+0xff8U]!=0x20010005U||
			*(uint32_t*)m->cfg.icache.cpu!=0x55667788U||m->regs[layout->chipid]!=m->cfg.chipid||
			m->regs[AD_GMU_FENCE_RANGE]!=layout->fence||m->regs[layout->retention]!=1U||
			m->regs[m->cfg.rscc+layout->sequence]!=0xeaaae5a0U||
			m->regs[m->cfg.rscc+layout->sequence+4U]!=0x0020edadU||
			m->regs[m->cfg.rscc+0x12U]!=layout->hidden||m->pdc[0x1140U]!=0x80000001U||
			m->regs[0x1f8c0U]!=0x9c40400U||!m->rsc_hidden)m->bad++;
		m->rsc_hidden=false;
		m->regs[AD_GMU_INIT_RESULT]=0x100U;m->boot_commands=0U;
	}
	if(reg==AD_GMU_HFI_INIT)m->regs[AD_GMU_HFI_STATUS]=value;
	if(reg==AD_GMU_INTR_SET){
		if(value==1U)hfi(m);
		if(value==BIT(30)&&!m->stall_oob){
			m->regs[AD_GMU_INTR_INFO]|=BIT(31);m->regs[A6_GMU_POWER]=0x28U;
		}
	}
	if(reg==AD_GMU_INTR_CLR)m->regs[AD_GMU_INTR_INFO]&=~value;
	if(reg==AD_GMU_RSCC_REQ){
		m->regs[AD_GMU_RSCC_ACK]=value;
		if(value==1U)m->regs[m->cfg.rscc+4U]=BIT(16);
		if(value==2U)m->wakes++;
	}
	if(reg==AD_GBIF_HALT){
		if(value)m->halts++;
		if(!m->stall_halt)m->regs[AD_GBIF_ACK]=value;
	}
	if(reg==0x16U)m->regs[0x17U]=value;
	if(reg==0x37U)m->regs[0x201U]&=~value;
	if(reg==AD_CP_WPTR)ring(m,value);
}
static const adreno_exec_ops ops={.power=power,.secure_init=secure,.zap=zap,.reset=reset,
	.release=noop,.now=now,.progress=progress,.written=written};
static int memory(adreno_mem*mem,size_t size,uint64_t iova){
	*mem=(adreno_mem){.cpu=zalloc(size),.size=size,.iova=iova,.cpu_coherent=true};
	return mem->cpu?0:ENOMEM;
}
static int cells(fdt tree,int node,const char*name,const uint32_t*values,unsigned count){
	fdt32_t data[8];
	if(count>ARRAY_SIZE(data))return -FDT_ERR_NOSPACE;
	for(unsigned i=0;i<count;i++)data[i]=cpu_to_fdt32(values[i]);
	return fdt_setprop(tree,node,name,data,count*4U);
}
static void bindings(void){
	fdt tree=malloc(4096U);
	int node,error=0;
	if(!check(tree!=NULL,"allocate A690 binding fixtures"))return;
	#define F(x) do{if((error=(x))<0)goto out;}while(0)
	#define C(name,...) do{const uint32_t data[]={__VA_ARGS__};F(cells(tree,node,name,data,ARRAY_SIZE(data)));}while(0)
	#define S(name,value) F(fdt_setprop(tree,node,name,value,sizeof(value)))
	F(fdt_create_empty_tree(tree,4096U));node=0;
	C("#address-cells",1U);C("#size-cells",1U);
	F(node=fdt_add_subnode(tree,0,"gmu@3d6a000"));
	S("compatible","qcom,adreno-gmu-690.0\0qcom,adreno-gmu");C("phandle",1U);
	C("reg",0x3d6a000U,0x34000U,0x3de0000U,0x10000U,0xb290000U,0x10000U);
	S("reg-names","gmu\0rscc\0gmu_pdc");
	F(node=fdt_add_subnode(tree,0,"gpu@3d00000"));
	S("compatible","qcom,adreno-690.0\0qcom,adreno");
	C("reg",0x3d00000U,0x40000U);S("reg-names","kgsl_3d0_reg_memory");C("qcom,gmu",1U);
	of_node gpu={.fdt=&tree,.node=node};
	adreno_dt_binding binding;
	check(!adreno_dt_parse(&gpu,&binding)&&!binding.downstream&&
		binding.info->chipid==0x06090000U&&binding.rscc.address==0x3de0000U&&
		binding.pdc.address==0xb290000U&&!binding.pdc_seq.size&&
		!adreno_dt_gmu_check(&binding.gmu),"associate mainline GPU with separate RSC and AOP PDC");
	S("compatible","qcom,kgsl-3d0");C("qcom,chipid",0x06090000U);
	F(fdt_delprop(tree,node,"qcom,gmu"));
	F(node=of_path_offset(tree,"/gmu@3d6a000"));S("compatible","qcom,gmu");
	gpu.node=of_path_offset(tree,"/gpu@3d00000");
	check(!adreno_dt_parse(&gpu,&binding)&&binding.downstream&&
		binding.rscc.address==0x3de0000U&&!binding.pdc_seq.size,
		"parse KGSL chip identity with catalog-selected block resource layout");
	S("reg-names","gmu\0missing\0gmu_pdc");
	check(adreno_dt_parse(&gpu,&binding)==ENOENT,"reject missing separate RSC before MMIO");
	S("reg-names","gmu\0rscc\0gmu_pdc");
	C("reg",0x3d6a000U,0x34000U,0x3de0000U,0x1000U,0xb290000U,0x10000U);
	check(adreno_dt_parse(&gpu,&binding)==ERANGE,"reject an RSC window missing the TCS drain registers");
out:
	check(error>=0,"construct A690 binding fixtures");
	free(tree);
	#undef S
	#undef C
	#undef F
}
static int external(void){
	file*source=NULL;
	void*data=NULL;
	size_t size=0;
	int error=file_open(NULL,&source,"/tests/adreno-a690.dtb",FILE_READ);
	if(error==ENOENT)return 0;
	if(error)return error;
	error=file_read_all(source,&data,&size);file_unref(source);
	if(error)return error;
	fdt tree=data;
	adreno_dt_binding binding;
	adreno_dt_level gx[15],cx[3];
	unsigned ng,nc;
	if(size<sizeof(struct fdt_header)||fdt_check_header(tree)||fdt_totalsize(tree)>size){error=EINVAL;goto out;}
	of_node gpu={.fdt=&tree,.node=of_node_offset_by_compatible(tree,-1,"qcom,adreno-690.0")};
	if(gpu.node<0){error=ENODEV;goto out;}
	if((error=adreno_dt_parse(&gpu,&binding))||
		(error=adreno_dt_gmu_check(&binding.gmu))||
		(error=adreno_dt_levels(&gpu,true,0U,0U,gx,ARRAY_SIZE(gx),&ng))||
		(error=adreno_dt_levels(&binding.gmu,false,0U,0U,cx,ARRAY_SIZE(cx),&nc)))goto out;
	if(binding.gpu_regs.address!=0x3d00000U||binding.gmu_regs.address!=0x3d6a000U||
		binding.rscc.address!=0x3de0000U||binding.pdc.address!=0xb290000U||binding.pdc_seq.size||
		ng!=8U||nc!=2U||gx[0].khz!=270000U||gx[ng-1U].khz!=690000U||
		cx[0].khz!=200000U||cx[1].khz!=500000U||
		fdt_stringlist_count(tree,binding.gmu.node,"clock-names")!=7)error=EINVAL;
	if(!error)log_debug("Adreno A690 external DT: %u GX, %u CX levels, seven clocks, separate RSC",ng,nc);
out:
	free(data);
	return error;
}
static int block_selftest(bool gen7){
	static const uint32_t firmware[]={
		0U,4U,0U,0U,0x11223344U,
		0x10007fe0U,4U,0U,0U,0x20010005U,
		0x4000U,4U,0U,0U,0x55667788U,
	};
	model*m=zalloc(sizeof(*m));
	uint32_t sequence,words[256];unsigned count;
	int error=0;
	passed=failed=0;
	if(!m)return ENOMEM;
	m->gen7=gen7;
	if(!gen7)bindings();
	#define REQUIRE(c,s) do{if(!check(c,s))goto out;}while(0)
	REQUIRE(!external(),"parse optional unmodified A690 runtime DT fixture");
	m->regs=vmalloc(0x100000U);m->pdc=zalloc(0x10000U);
	REQUIRE(m->regs&&m->pdc,"allocate A690 register windows");memzero(m->regs,0x100000U);
	const adreno_info*info=adreno_info_lookup(gen7?0x43050a01U:0x06090000U);
	if(gen7){
		REQUIRE(info&&info->family==ADRENO_7XX_GEN2&&info->backend==&adreno_gen7_backend&&
			info->gmu_chipid==0x07020100U&&info->backend->paint_isa==7U&&
			!strcmp(info->firmware[ADRENO_FW_GMU],"gmu_gen70200.bin")&&
			!strcmp(info->firmware[ADRENO_FW_SQE],"a740_sqe.fw"),"select A740 catalog and Gen7 ISA");
	}else REQUIRE(info&&info->family==ADRENO_6XX_GEN4&&info->hfi_version==2U&&
		!info->zap_resume&&info->apriv&&info->backend==&adreno_gen6_block_backend&&
		!strcmp(info->firmware[ADRENO_FW_GMU],"a660_gmu.bin")&&
		!strcmp(info->firmware[ADRENO_FW_SQE],"a660_sqe.fw"),"select A690 catalog and retained PAS policy");
	check(adreno_info_match(info->compatible)==info&&
		!adreno_info_match("qcom,adreno-999.0")&&!adreno_info_match(NULL),
		"resolve compatible strings through catalog data and reject unlisted hardware");
	m->cfg=(adreno_exec_config){.info=info,.ops=&ops,.context=m,.firmware=firmware,
		.firmware_size=sizeof(firmware),.mmio_count=2U,
		.mmio={{.base=(void*)m->regs,.size=0x100000U},
			{.base=(void*)m->pdc,.offset=0x7590000U,.size=0x10000U}},
		.rscc=0x38000U,.pdc=0x1d64000U,.emulated=true,.chipid=info->gmu_chipid,.zap=true,
		.gx_count=3U,.cx_count=3U,.gx={{0},{1U,0U,270000U},{2U,0U,690000U}},
		.cx={{0},{1U,0U,200000U},{2U,0U,500000U}},
		.bw_table=adreno_info_lookup(0x06090000U)->bw_table,.bw_words=160U,
		.gbif=info->gbif,.gbif_count=info->gbif_count};
	REQUIRE(!memory(&m->cfg.hfi,16384U,0x61000000U)&&
		!memory(&m->cfg.icache,0xffc000U,0x4000U)&&!memory(&m->cfg.dummy,16384U,0x60000000U)&&
		!memory(&m->cfg.debug,7U*4096U,0x60400000U)&&!memory(&m->cfg.log,16384U,0x61010000U)&&
		!memory(&m->cfg.sqe,4096U,0x1000000U)&&!memory(&m->cfg.ring,32768U,UINT64_C(0x100100000))&&
		!memory(&m->cfg.memstore,4096U,UINT64_C(0x100110000)),"allocate block GMU aliases and 64-bit GPU buffers");
	if(gen7)REQUIRE(!memory(&m->cfg.pwrup,8192U,UINT64_C(0x100120000)),"allocate Gen7 CP power-up list");
	m->cfg.firmware_size--;
	check(adreno_exec_init(&m->exec,&m->cfg)==EBADMSG&&!m->writes&&!m->power,
		"prevalidate malformed block firmware before power or MMIO");
	m->cfg.firmware_size++;
	if(gen7){
		m->cfg.gx_count=16U;
		m->cfg.cx_count=4U;
		for(unsigned i=0;i<m->cfg.gx_count;i++)
			m->cfg.gx[i]=(adreno_level){.vote=0x300U+i,.khz=i*50000U};
		for(unsigned i=0;i<m->cfg.cx_count;i++)
			m->cfg.cx[i]=(adreno_level){.vote=0x500U+i,.khz=i*200000U};
		m->cfg.gx_count++;
		check(adreno_exec_init(&m->exec,&m->cfg)==EINVAL&&!m->writes&&!m->power,
			"reject excess GX levels before power or HFI writes");
		m->cfg.gx_count--,m->cfg.cx_count++;
		check(adreno_exec_init(&m->exec,&m->cfg)==EINVAL&&!m->writes&&!m->power,
			"reject excess CX levels before power or HFI writes");
		m->cfg.cx_count--;
	}
	REQUIRE(!adreno_exec_init(&m->exec,&m->cfg),"validate block backend without AQE or Gen8 shaders");
	REQUIRE(!adreno_exec_start(&m->exec)&&!m->bad&&m->commands==(gen7?6U:5U)&&m->cp_starts==1U&&
		m->secure_calls==1U&&m->zap_loads==1U,"start block firmware and HFI v2 before secure aperture and CP");
	if(gen7){
		check(m->regs[0x87fU]==(BIT(31)|0x1f8c0U)&&!m->regs[0x87dU]&&!m->regs[0x87eU]&&
			m->regs[0x844U]==0x6fU&&m->regs[0xa98U]==0x11000cU&&m->regs[0xa99U]==1U&&
			m->regs[0xe0bU]==0x1000000U&&m->regs[0xe0dU]==0x12fffffU&&
			((uint32_t*)m->cfg.pwrup.cpu)[3]==16U<<8,"program Gen7 shadow, GMEM and CP restore list");
		check(m->regs[AD_GMU_CGC_MODE]==0x20202U&&!m->regs[0xaeU],
			"initialize Gen7 GMU clock gating with GX gating disabled");
	}else{
		check(m->regs[0x87fU]==(BIT(31)|0x11c00U)&&!m->regs[0x872U]&&
			m->regs[0x844U]==0x6eU&&m->regs[AD_CP_RB_CNTL]==0x20cU&&
			m->regs[0x804U]==0x110008U&&m->regs[0x805U]==1U&&!m->regs[0xe0bU],
			"program APRIV and RPTR shadow with infinite protection span in slot 47");
		check(m->regs[0x8e08U]==0x816U&&m->regs[0xb604U]==6U&&m->regs[0xae02U]==0x26U&&
			m->regs[0xe01U]==0x600000U&&m->regs[0x534U]==1U,"program sourced UBWC4 and highest bank bit 16");
		check(m->regs[0x23b09U]==0x20200U&&m->regs[0x23b0aU]==0x10111U&&
			m->regs[0x23b0bU]==0x5555U&&m->regs[0xaeU]==0x8aa8aa82U&&m->regs[0x1a880U]&1U,
			"load A690 HWCG while protecting SP clock programming");
		check(m->regs[0x8c2U]==0x02000140U&&m->regs[0xb34U]==0x20U&&
			m->regs[0xb609U]==0x3fe05ff4U&&m->regs[0xb60cU]==0x3f0243f0U,
			"initialize expanded ROQ, LPAC FIFO and Linux bicubic filter coefficients");
	}
	REQUIRE(!adreno_exec_nop(&m->exec,&sequence)&&!adreno_exec_wait(&m->exec,sequence,10U)&&
		sequence==1U&&!m->bad,"retire CACHE_FLUSH_TS fence above 4 GiB");
	adreno_2d_op op={.opcode=ADRENO_2D_FILL,.dw=4U,.dh=3U,.argb=0xff123456U,
		.dst={.iova=UINT64_C(0x100200000),.size=2048U,.width=16U,.height=16U,.stride=128U}};
	words[0]=0xdeadbeefU;
	check(adreno_gen6_2d_emit(&m->exec,&op,words,1U,&count)==ENOSPC&&!count&&words[0]==0xdeadbeefU,
		"reject a short native blit buffer without partial output");
	REQUIRE(!adreno_exec_blit_wait(&m->exec,&op,10U)&&m->blits==1U&&!m->bad,
		"emit 64-bit native 2D with A690 CCU partition and no A630 ECO toggle");
	uint32_t request[]={0U,1U,1U,0U};
	const int expected[]={EPROTO,EPROTO,ETIMEDOUT,EIO};
	for(unsigned i=0;i<ARRAY_SIZE(expected);i++){
		m->ack_mode=i+1U;
		check(adreno_hfi_command(&m->exec,30U,request,4U)==expected[i],
			"reject wrong HFI v2 ACK type, size, missing ACK and firmware failure");
	}
	m->ack_mode=0U;
	for(unsigned i=0;i<3U;i++){
		REQUIRE(!adreno_exec_stop(&m->exec)&&!m->power&&m->exec.sleeping&&
			m->exec.zap_on&&!m->zap_stops,"retain PAS across normal RSC sleep");
		REQUIRE(!adreno_exec_start(&m->exec)&&!m->bad&&m->zap_loads==1U&&m->wakes==i+1U,
			"restart RSC and HFI without reauthenticating PAS");
	}
	check(m->zap_kept==3U&&m->secure_calls==4U&&m->halts==6U,
		"repeat aperture per start and drain GBIF clients then arbiter per stop");
	REQUIRE(!adreno_exec_stop(&m->exec),"stop before secure failure injection");
	m->reject_secure=true;
	check(adreno_exec_start(&m->exec)==EACCES&&!m->power&&m->exec.zap_on&&
		!m->zap_stops&&m->resets==1U&&!m->bad,"unwind aperture failure after wake retaining PAS");
	m->reject_secure=false;
	m->stall_oob=true;
	check(adreno_exec_start(&m->exec)==ETIMEDOUT&&!m->power&&m->exec.zap_on&&
		!m->zap_stops&&!m->bad,"unwind an OOB timeout without secure programming or PAS teardown");
	m->stall_oob=false;
	REQUIRE(!adreno_exec_start(&m->exec)&&adreno_exec_zap_release(&m->exec)==EBUSY,
		"restart after unwind and refuse PAS release while powered");
	m->stall_halt=true;
	check(adreno_exec_stop(&m->exec)==ETIMEDOUT&&m->power&&m->exec.zap_on,
		"retain power and PAS when graceful GBIF drain fails");
	m->stall_halt=false;
	REQUIRE(!adreno_exec_abort(&m->exec)&&!m->power&&!m->bad&&!m->zap_stops,
		"force drain outstanding RSC votes and reset CM3 before core reset");
	m->allow_release=true;
	check(!adreno_exec_zap_release(&m->exec)&&!m->exec.zap_on&&m->zap_stops==1U&&
		!adreno_exec_zap_release(&m->exec)&&m->zap_stops==1U,"release PAS only once at explicit powered-off teardown");
out:
	if(m->exec.power_on)(void)adreno_exec_abort(&m->exec);
	adreno_mem*mem[]={&m->cfg.hfi,&m->cfg.icache,&m->cfg.dummy,&m->cfg.debug,&m->cfg.log,
		&m->cfg.sqe,&m->cfg.ring,&m->cfg.memstore,&m->cfg.pwrup};
	for(unsigned i=0;i<ARRAY_SIZE(mem);i++)free(mem[i]->cpu);
	if(m->regs)vfree(m->regs);
	free(m->pdc);free(m);
	log_info("Adreno %s self test: %u passed, %u failed",gen7?"A740":"A690",passed,failed);
	return error?:failed?EIO:0;
}
static int adreno_a690_selftest(void){return block_selftest(false);}
static int adreno_a740_selftest(void){return block_selftest(true);}
REGISTER_DRIVER_SELFTEST(adreno_a690,"adreno-a690","Adreno A690 block execution",adreno_a690_selftest,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(adreno_a740,"adreno-a740","Adreno A740 block execution",adreno_a740_selftest,SELFTEST_DEFAULT);
