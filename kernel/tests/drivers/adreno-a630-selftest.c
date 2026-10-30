/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/gpu/adreno/a6xx.h"
#include"../../drivers/gpu/adreno/paint.h"
#include"../../drivers/gpu/adreno/paint-cases.h"
#include<kernel/mm/fault.h>
#include<kernel/tests/selftest.h>
#include<libfdt.h>

typedef struct model{
	adreno_exec exec;
	adreno_exec_config cfg;
	uint32_t*regs,pdc[0x1600],seq[1024];
	unsigned power,commands,bad,blits,ack_mode,secure_calls,cp_starts;
	unsigned zap_loads,zap_resumes,zap_stops;
	bool reject_secure,reject_resume,allow_zap_stop;
	uint64_t time;
}model;
static unsigned passed,failed;
static bool check(bool good,const char*name){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",name);}
	return good;
}

static bool gen6_paint_packets(const uint32_t*words,unsigned count){
	unsigned dispatches=0;
	for(unsigned i=0;i<count;){
		uint32_t header=words[i++];
		unsigned type=header>>28,n=type==4U?header&127U:header&0x3fffU;
		if(n>count-i)return false;
		if(type==4U){if(!n)return false;}else if(type==7U){
			switch((header>>16)&127U){
			case AD_CP_EVENT:
				if(n==1U){
					if(words[i]!=0x31U&&words[i]!=0x3fU)return false;
				}else if(n!=4U||words[i]!=(4U|BIT(30)))return false;
				break;
			case AD_CP_WAIT_IDLE:if(n)return false;break;
			case 0x34U:if(n<3U)return false;break;
			case 0x65U:if(n!=1U||words[i]!=8U)return false;break;
			case 0x33U:if(n!=4U||words[i])return false;dispatches++;break;
			default:return false;
			}
		}else return false;
		i+=n;
	}
	return dispatches!=0;
}

static bool catalog_paint(const adreno_info*info){
	unsigned isa=info->backend->paint_isa;
	size_t size=adreno_paint_library_size(isa);
	uint32_t offsets[GFX2D_OP_COUNT],*words=malloc(ADRENO_PAINT_WORDS*4U);
	uint8_t*code=malloc(size),*pixels=malloc(8192U);
	bool valid=size&&code&&words&&pixels;
	if(!valid)goto out;
	adreno_paint_library_copy(isa,code,offsets);
	gfx_bo bo={.cpu=pixels,.width=16,.height=16,.stride=128,.size=4096,.writable=true},source=bo;
	source.cpu=pixels+4096U;
	adreno_paint_addresses addresses={.source=0x74000000U,.destination=0x71000000U,
		.command=0x72000000U,.temporary=0x73000000U,.scratch=0x75000010U,.isa=isa};
	for(unsigned test=0;test<ARRAY_SIZE(paint_cases)&&valid;test++){
		const paint_case*spec=&paint_cases[test];
		gfx2d_op op={.dst=&bo};
		bo.format=spec->destination,source.format=spec->source;
		paint_case_init(spec,&op.cmd);
		if(gfx2d_uses_source(op.cmd.op))op.src=&source;
		adreno_compute_state state={0};
		for(unsigned cached=0;cached<2U;cached++){
			unsigned count=0,offset=offsets[op.cmd.op];
			int error=adreno_paint_emit_cached(&op,0x3000000U+offset,&addresses,
				words,ADRENO_PAINT_WORDS,&count,&state);
			valid=!error&&count&&state.shader&&state.shader->isa==6U&&
				offset<=size&&state.shader->size<=size-offset&&
				!memcmp(code+offset,state.shader->code,state.shader->size)&&gen6_paint_packets(words,count);
			if(!valid){
				log_error("A630 catalog %#x paint %s cached %u error %d violates Gen6 packets",
					info->chipid,spec->name,cached,error);
				break;
			}
		}
	}
out:
	free(words);free(code);free(pixels);
	return valid;
}

static void catalog_packets(void){
	uint32_t rejected[]={0x70970001U,0x08000001U};
	check(!gen6_paint_packets(rejected,ARRAY_SIZE(rejected)),"reject the captured newer-generation thread-control packet");
	for(unsigned revision=1;revision<=2U;revision++){
		const adreno_info*info=adreno_info_lookup(0x06030000U|revision);
		if(check(info&&info->backend&&info->backend->paint&&info->backend->paint_isa==6U,
			"A630 catalog revisions select Gen6 shader metadata"))
			check(catalog_paint(info),"catalog-selected A630 paint libraries emit only Gen6 packets when cold or cached");
	}
}
static int power(void*context,bool on){
	model*m=context;
	m->power=on;
	if(on)m->regs[AD_CP_RPTR]=0U;
	return 0;
}
static int noop(void*context){(void)context;return 0;}
static int secure(void*context){
	model*m=context;
	if(!m->power||!m->exec.firmware_started||!m->exec.oob||m->regs[A6_GMU_POWER]!=0x28U){
		m->bad++;return EHOSTDOWN;
	}
	m->secure_calls++;
	return m->reject_secure?EACCES:0;
}
static int zap(void*context,bool on){
	model*m=context;
	if(!on){
		m->zap_stops++;
		if(!m->allow_zap_stop){m->bad++;return EPERM;}
		return 0;
	}
	if(m->exec.zap_on){m->zap_resumes++;return m->reject_resume?EIO:0;}
	m->zap_loads++;
	return 0;
}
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
	const unsigned ids[]={0U,1U,4U,3U,5U},sizes[]={5U,2U,43U,160U,1U};
	if(m->commands<ARRAY_SIZE(ids)){
		unsigned index=m->commands;
		if(id!=ids[index]||count!=sizes[index])m->bad++;
		if(!id&&(request[2]!=0x60020000U||request[3]!=16384U||request[4]!=1U))m->bad++;
		if(id==4U&&(request[1]!=2U||request[2]!=2U||request[6]!=200000U||request[38]!=200000U))m->bad++;
	}
	m->commands++;
	if(m->ack_mode==3U)return;
	response[0]=(4U<<8)|((m->ack_mode==1U?1U:2U)<<16)|(m->ack_mode==5U?0U:126U);
	response[1]=(request[0]&0xfff000ffU)^(m->ack_mode==2U?1U:0U);
	response[2]=m->ack_mode==4U?1U:0U;
	response[3]=id==1U?request[1]:0x0e550e55U;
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
			if(reg+count>0xa0000U/4U){m->bad++;break;}
			for(unsigned i=0;i<count;i++)m->regs[reg+i]=words[(ptr+i)%size];
		}else if(type!=7U){m->bad++;break;}
		if(type==7U&&op==0x21U&&count==3U){
			reg=words[ptr];
			if(reg!=0x8e04U)m->bad++;
			else m->regs[reg]=(m->regs[reg]&words[(ptr+1U)%size])|words[(ptr+2U)%size];
		}
		if(type==7U&&op==AD_CP_BLIT){
			if(m->regs[0x8e04U]!=0x05100000U||m->regs[0x8e07U]!=0x10000000U||
				m->regs[0x8400U]!=m->regs[0x8c00U]||m->regs[0xacc0U]!=0xf180U)m->bad++;
			m->blits++;
		}
		if(type==7U&&op==AD_CP_EVENT&&count==4U){
			uint64_t address=words[(ptr+1U)%size]|((uint64_t)words[(ptr+2U)%size]<<32);
			if(address==m->cfg.memstore.iova&&words[ptr]==(4U|BIT(31))){
				*(uint32_t*)m->cfg.memstore.cpu=words[(ptr+3U)%size];
				m->regs[0x201U]|=BIT(20);
			}else if(address!=m->cfg.memstore.iova+16U||!(words[ptr]&BIT(30)))m->bad++;
		}
		ptr=(ptr+count)%size;
	}
	if(!budget)m->bad++;
	m->regs[AD_CP_RPTR]=ptr;
}
static void written(void*context,uint32_t reg,uint32_t value){
	model*m=context;
	if(reg==A6_CP_SQE_CNTL&&value==1U)m->cp_starts++;
	if(reg==AD_GMU_RESET&&!value){
		if(m->regs[AD_GMU_ITCM]!=0x11223344U||m->regs[AD_GMU_ITCM+1U]!=0x55667788U)m->bad++;
		m->regs[AD_GMU_INIT_RESULT]=m->regs[AD_GMU_DTCM+0xff8U]?0x100U:0xbabefaceU;
	}
	if(reg==AD_GMU_HFI_INIT)m->regs[AD_GMU_HFI_STATUS]=value;
	if(reg==AD_GMU_INTR_SET){
		if(value==1U)hfi(m);
		if(value==BIT(16))m->regs[AD_GMU_INTR_INFO]|=BIT(24);
		if(value==BIT(22))m->regs[AD_GMU_INTR_INFO]|=BIT(30);
		if(value==BIT(23))m->regs[AD_GMU_INTR_INFO]|=BIT(31);
	}
	if(reg==AD_GMU_INTR_CLR)m->regs[AD_GMU_INTR_INFO]&=~value;
	if(reg==A6_GMU_SPTP)m->regs[A6_GMU_POWER]=value==0x778000U?0x28U:0x2cU;
	if(reg==A6_GMU_BOOT&&value)m->regs[0x1f8ecU]=0xfU;
	if(reg==AD_GMU_RSCC_REQ){
		m->regs[AD_GMU_RSCC_ACK]=value;
		if(value==1U)m->regs[m->cfg.rscc+4U]=BIT(16);
	}
	if(reg==0x3080U)m->regs[0x3081U]=value;
	if(reg==0x37U)m->regs[0x201U]&=~value;
	if(reg==AD_CP_WPTR)ring(m,value);
}
static const adreno_exec_ops ops={.power=power,.secure_init=secure,.zap=zap,.reset=noop,
	.release=noop,.now=now,.progress=progress,.written=written};
static int memory(adreno_mem*mem,size_t size,uint64_t iova){
	*mem=(adreno_mem){.cpu=zalloc(size),.size=size,.iova=iova};
	return mem->cpu?0:ENOMEM;
}
static int raw_write(void*context,unsigned region,size_t offset,const void*data,size_t size){
	unsigned*writes=context;
	(void)region;(void)offset;(void)data;(void)size;(*writes)++;
	return 0;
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
	if(!check(tree!=NULL,"allocate A630 binding fixtures"))return;
	#define F(x) do{if((error=(x))<0)goto out;}while(0)
	#define C(name,...) do{const uint32_t data[]={__VA_ARGS__};F(cells(tree,node,name,data,ARRAY_SIZE(data)));}while(0)
	#define S(name,value) F(fdt_setprop(tree,node,name,value,sizeof(value)))
	F(fdt_create_empty_tree(tree,4096U));node=0;
	C("#address-cells",1U);C("#size-cells",1U);
	F(node=fdt_add_subnode(tree,0,"gmu@506a000"));
	S("compatible","qcom,adreno-gmu-630.2\0qcom,adreno-gmu");C("phandle",1U);
	C("reg",0x506a000U,0x30000U,0xb280000U,0x10000U,0xb480000U,0x10000U);
	S("reg-names","gmu\0gmu_pdc\0gmu_pdc_seq");
	F(node=fdt_add_subnode(tree,0,"gpu@5000000"));
	S("compatible","qcom,adreno-630.2\0qcom,adreno");
	C("reg",0x5000000U,0x40000U);S("reg-names","kgsl_3d0_reg_memory");C("qcom,gmu",1U);
	of_node gpu={.fdt=&tree,.node=node};
	adreno_dt_binding binding;
	check(!adreno_dt_parse(&gpu,&binding)&&!binding.downstream&&
		binding.info->chipid==0x06030002U&&binding.rscc.address==0x508d000U&&
		binding.pdc.address==0xb280000U&&binding.pdc_seq.address==0xb480000U,
		"resolve mainline SDM845 GMU, embedded RSC and separate PDC resources");
	S("compatible","qcom,kgsl-3d0");C("qcom,chipid",0x06030002U);
	F(fdt_delprop(tree,node,"qcom,gmu"));
	F(node=fdt_path_offset(tree,"/gmu@506a000"));S("compatible","qcom,gmu");
	gpu.node=fdt_path_offset(tree,"/gpu@5000000");
	check(!adreno_dt_parse(&gpu,&binding)&&binding.downstream&&
		binding.rscc.address==0x508d000U,"resolve legacy KGSL identity and common GMU resource names");
	S("reg-names","gmu\0missing\0gmu_pdc_seq");
	check(adreno_dt_parse(&gpu,&binding)==ENOENT,"reject missing PDC resources before MMIO access");
out:
	check(error>=0,"construct valid A630 binding fixtures");
	free(tree);
	#undef S
	#undef C
	#undef F
}
static int adreno_a630_selftest(void){
	static const uint32_t firmware[]={0x11223344U,0x55667788U},bw[160]={0};
	model*m=zalloc(sizeof(*m));
	unsigned writes=0,count=0;
	uint32_t sequence,words[256];
	int error=0;
	passed=failed=0;
	if(!m)return ENOMEM;
	catalog_packets();
	bindings();
	#define REQUIRE(c,s) do{if(!check(c,s))goto out;}while(0)
	check(adreno_gmu_fw_load_legacy(firmware,32769U,raw_write,&writes)==EBADMSG&&
		adreno_gmu_fw_load_legacy(firmware,7U,raw_write,&writes)==EBADMSG&&
		adreno_gmu_fw_load_legacy(firmware,0U,raw_write,&writes)==EINVAL&&!writes,
		"reject invalid legacy firmware lengths before touching ITCM");
	check(!adreno_gmu_fw_load_legacy(firmware,sizeof(firmware),raw_write,&writes)&&writes==1U,
		"load a bounded raw legacy image without block headers");
	m->regs=vmalloc(0xa0000U);
	REQUIRE(m->regs,"allocate GPU and GMU model registers");
	memzero(m->regs,0xa0000U);
	m->cfg=(adreno_exec_config){.info=adreno_info_lookup(0x06030002U),.ops=&ops,.context=m,
		.firmware=firmware,.firmware_size=sizeof(firmware),.mmio_count=3U,
		.mmio={{.base=(void*)m->regs,.size=0xa0000U},
			{.base=(void*)m->pdc,.offset=0x400000U,.size=sizeof(m->pdc)},
			{.base=(void*)m->seq,.offset=0x440000U,.size=sizeof(m->seq)}},
		.rscc=0x23400U,.pdc=0x100000U,.pdc_seq=0x110000U,.emulated=true,
		.gx_count=2U,.cx_count=2U,.gx={{0},{1U,1U,200000U}},.cx={{0},{1U,1U,200000U}},
		.bw_table=bw,.bw_words=ARRAY_SIZE(bw),.chipid=0x06030200U,.zap=true};
	REQUIRE(m->cfg.info&&m->cfg.info->hfi_version==1U&&
		m->cfg.info->zap_resume&&m->cfg.info->backend==&adreno_gen6_backend&&
		adreno_info_lookup(0x06030001U),
		"select A630 revisions and legacy firmware protocol from the catalog");
	REQUIRE(!memory(&m->cfg.hfi,16384U,0x60010000U)&&!memory(&m->cfg.debug,16384U,0x60020000U)&&
		!memory(&m->cfg.log,16384U,0x60030000U)&&!memory(&m->cfg.sqe,4096U,0x1000000U)&&
		!memory(&m->cfg.ring,32768U,0x100000U)&&!memory(&m->cfg.memstore,4096U,0x110000U),
		"allocate legacy memory without Gen8 cache or AQE buffers");
	REQUIRE(!adreno_exec_init(&m->exec,&m->cfg),"validate the legacy backend configuration");
	error=adreno_exec_start(&m->exec);
	REQUIRE(!error&&!m->bad&&m->commands==5U&&m->power&&m->secure_calls==1U&&m->cp_starts==1U&&
		m->regs[A6_CP_SQE_CNTL]==1U&&m->zap_loads==1U&&!m->zap_resumes&&!m->zap_stops&&
		!m->regs[AD_CP_SQE_CNTL]&&m->seq[0]==0xfebea1e1U&&m->regs[0xb604U]==4U,
		"start GMU and CP with legacy ACKs omitting returned size/type");
	check(m->exec.active_gx==m->cfg.gx_count-1U&&m->exec.active_bw==0xffU&&
		m->regs[0x1cbfdU]==((3U<<28)|(m->cfg.gx_count-1U))&&m->regs[0x1cbfeU]==0xffU,
		"legacy DCVS acknowledges the highest OPP and firmware-selected bandwidth");
	REQUIRE(!adreno_exec_nop(&m->exec,&sequence)&&!adreno_exec_wait(&m->exec,sequence,10U)&&
		sequence==1U&&!m->bad,"retire a legacy CACHE_FLUSH_TS fence through its interrupt map");
	adreno_2d_op op={.opcode=ADRENO_2D_FILL,.dw=4U,.dh=3U,.argb=0xff123456U,
		.dst={.iova=0x200000U,.size=2048U,.width=16U,.height=16U,.stride=128U}};
	words[0]=0xdeadbeefU;
	check(adreno_gen6_2d_emit(&m->exec,&op,words,1U,&count)==ENOSPC&&!count&&words[0]==0xdeadbeefU,
		"reject a short blit buffer without partial output");
	op.dst.iova=UINT64_C(0x100000000);
	check(adreno_gen6_2d_emit(&m->exec,&op,words,ARRAY_SIZE(words),&count)==ERANGE&&!count,
		"reject an A630 surface outside its 32-bit virtual aperture");
	op.dst.iova=0x200000U;
	REQUIRE(!adreno_exec_blit_wait(&m->exec,&op,10U)&&m->blits==1U&&!m->bad&&
		m->regs[0x8e04U]==0x04100000U&&!m->regs[0x8500U],
		"emit A630 2D state and restore the baseline blit workaround bits");
	uint32_t request[]={0U};
	const int expected[]={EPROTO,EPROTO,ETIMEDOUT,EIO,EPROTO};
	for(unsigned i=0;i<ARRAY_SIZE(expected);i++){
		m->ack_mode=i+1U;
		check(adreno_hfi_command(&m->exec,10U,request,1U)==expected[i],
			"reject wrong protocol, corrupt/missing ACK, firmware error and wrong ACK ID");
	}
	m->ack_mode=0U;
	REQUIRE(!adreno_exec_stop(&m->exec)&&!m->power&&m->exec.sleeping,
		"drain A630 and put its RSC into sleep before dropping power");
	check(m->exec.zap_on&&m->zap_loads==1U&&!m->zap_stops,
		"retain authenticated PAS across normal GPU collapse");
	m->regs[AD_GMU_DTCM+0xff8U]=0x20010005U;
	REQUIRE(!adreno_exec_start(&m->exec)&&!m->bad&&m->commands==15U&&
		m->secure_calls==2U&&m->cp_starts==2U&&m->zap_loads==1U&&m->zap_resumes==1U,
		"wake RSC and GX before secure aperture programming on restart");
	check(!adreno_exec_stop(&m->exec)&&!m->power,"stop a restarted legacy backend");
	m->reject_secure=true;
	check(adreno_exec_start(&m->exec)==EACCES&&!m->bad&&!m->power&&
		!m->exec.power_on&&m->secure_calls==3U&&m->cp_starts==2U&&
		m->exec.zap_on&&!m->zap_stops,
		"unwind a secure aperture failure after wake without starting CP");
	m->reject_secure=false;
	m->reject_resume=true;
	check(adreno_exec_start(&m->exec)==EIO&&!m->bad&&!m->power&&m->exec.zap_on&&
		m->zap_loads==1U&&m->zap_resumes==2U&&!m->zap_stops,
		"preserve loaded PAS after a failed resume without reloading or shutting it down");
	m->reject_resume=false;
	REQUIRE(!adreno_exec_start(&m->exec)&&!m->bad&&m->zap_loads==1U&&m->zap_resumes==3U&&
		adreno_exec_zap_release(&m->exec)==EBUSY&&!m->zap_stops,
		"resume the retained PAS and refuse teardown while GPU is powered");
	REQUIRE(!adreno_exec_stop(&m->exec)&&m->exec.zap_on&&!m->zap_stops,
		"keep PAS loaded through repeated runtime stop");
	m->allow_zap_stop=true;
	check(!adreno_exec_zap_release(&m->exec)&&!m->exec.zap_on&&m->zap_stops==1U&&
		!adreno_exec_zap_release(&m->exec)&&m->zap_stops==1U,
		"release PAS only at explicit final teardown and make release idempotent");
out:
	if(m->exec.power_on)(void)adreno_exec_abort(&m->exec);
	adreno_mem*mem[]={&m->cfg.hfi,&m->cfg.debug,&m->cfg.log,&m->cfg.sqe,&m->cfg.ring,&m->cfg.memstore};
	for(unsigned i=0;i<ARRAY_SIZE(mem);i++)free(mem[i]->cpu);
	if(m->regs)vfree(m->regs);
	free(m);
	log_info("Adreno A630 self test: %u passed, %u failed",passed,failed);
	return error?:failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(adreno_a630,"adreno-a630","Adreno A630 legacy execution",adreno_a630_selftest,SELFTEST_DEFAULT);
