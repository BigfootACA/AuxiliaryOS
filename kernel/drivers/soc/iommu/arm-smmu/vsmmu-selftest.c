// SPDX-License-Identifier: GPL-2.0-only

#define TAG "arm-smmu-vsmmu"
#include"arm-smmu.h"
#include<kernel/tests/selftest.h>

#define SLOTS 24U
#define SLOT_REGS (SMMU_ID0_NUMSMRG+1U)
#define CBS 21U
#define PAGE 0x1000U
#define CB(n) ((2U+(n))*PAGE)
#define REG(f,offset) ((f)->regs[(offset)/sizeof(uint32_t)])
#define CONSUMER_STREAMS 3U
#define HANDOFF_CB_SCTLR 1U
#define HANDOFF_CB_FSR 2U
#define HANDOFF_CB_CBAR 4U
#define HANDOFF_FAULT_S2CR(f) (SMMU_S2CR_TYPE_FAULT|((f)->hw.profile->s2cr_shcfg?SMMU_S2CR_SHCFG_NSH:0U))

/* Indexed HLOS routes captured before the GPU SMMU was used. */
static const uint32_t incoming_smr[CONSUMER_STREAMS]={SMMU_SMR_VALID|5U,SMMU_SMR_VALID,SMMU_SMR_VALID|1U};
static const uint32_t incoming_s2cr[CONSUMER_STREAMS]={4U,2U,3U};
static const uint32_t incoming_scr0=SMMU_SCR0_GFRE|SMMU_SCR0_GCFGFRE;
static const uint16_t consumer_ids[CONSUMER_STREAMS]={5U,0U,1U};
static const uint16_t consumer_masks[CONSUMER_STREAMS]={0U,0U,0U};

struct vsmmu{
	arm_smmu_hw hw;
	device provider,gpu,gmu;
	fdt tree;
	uint64_t dt[128];
	uint32_t regs[CB(25)/sizeof(uint32_t)];
	int slots[SLOTS],banks[CBS];
	bool table_mode,handoff,sync_stuck;
	bool deny_smr1,deny_s2cr1;
	bool qcom_firmware_quirk,arm_attach_flush_failure,deny_scr0_exid,clientpd_zero;
	bool restore_rejected,handoff_rejected;
	uint32_t reject_restore_reg;
	uint32_t handoff_rejected_reg,handoff_rejected_value;
	uint32_t readonly_cbs;
	uint32_t restore_smr_attempted,restore_s2cr_attempted;
	uint32_t handoff_smr_readable,handoff_s2cr_readable;
	bool unknown_slot_access,unexpected_handoff_read,clientpd;
	bool wrote_handoff_ttbr,wrote_incoming_scr0;
	uint8_t handoff_cb_writes[SMMU_MAX_CONTEXTS];
	unsigned sequence,route_write,invalidate,sync,sync_count,gfsr_reads,gfsr_sequence;
};

static unsigned guest_slot_count(struct vsmmu*f){
	return REG(f,SMMU_GR0_ID0)&SMMU_ID0_NUMSMRG;
}

/* Nothing bypasses translation and what has no route faults. */
static bool port_closed(struct vsmmu*f){
	return (REG(f,SMMU_GR0_SCR0)&(SMMU_SCR0_CLIENTPD|SMMU_SCR0_USFCFG))==SMMU_SCR0_USFCFG;
}

static bool s2cr_offset(uint32_t offset){
	return offset>=SMMU_GR0_S2CR(0)&&offset<SMMU_GR0_S2CR(SLOT_REGS);
}

static int stream_index(uint32_t offset){
	if(s2cr_offset(offset))return (int)((offset-SMMU_GR0_S2CR(0))/4U);
	if(offset>=SMMU_GR0_SMR(0)&&offset<SMMU_GR0_SMR(SLOT_REGS))
		return (int)((offset-SMMU_GR0_SMR(0))/4U);
	return -1;
}

/* IDR counts do not imply that every virtual slot has a backing entry. */
static int slot_offset(struct vsmmu*f,uint32_t offset,uint32_t*physical){
	int index=stream_index(offset);
	int slot;

	*physical=offset;
	if(index<0)return 0;
	if((unsigned)index>=guest_slot_count(f))return ERANGE;
	if(!f->table_mode)return 0;
	if((unsigned)index>=ARRAY_SIZE(f->slots)||(slot=f->slots[index])<0)return ENOENT;
	*physical=s2cr_offset(offset)?SMMU_GR0_S2CR((unsigned)slot):SMMU_GR0_SMR((unsigned)slot);
	return 0;
}

static int read_reg(struct vsmmu*f,uint32_t offset,uint32_t*value){
	uint32_t raw,physical;
	int error=slot_offset(f,offset,&physical);

	if(error)return error;
	raw=REG(f,physical);
	if(f->table_mode&&s2cr_offset(offset)&&!(raw&SMMU_S2CR_TYPE_MASK)){
		unsigned cb=raw&SMMU_S2CR_CBNDX_MASK,bank=0;

		while(bank<CBS&&f->banks[bank]!=(int)cb)bank++;
		if(bank==CBS)return ENOENT;
		raw=(raw&~SMMU_S2CR_CBNDX_MASK)|bank;
	}
	if(offset==SMMU_GR0_TLBGSTATUS&&f->sync_stuck)raw|=SMMU_TLB_ACTIVE;
	*value=raw;
	return 0;
}

static int cb_index(uint32_t offset){
	if(offset>=CB(0))return (int)(offset/PAGE)-2;
	if(offset>=PAGE+SMMU_GR1_CBAR(0)&&offset<PAGE+SMMU_GR1_CBAR(CBS))
		return (int)((offset-PAGE-SMMU_GR1_CBAR(0))/4U);
	if(offset>=PAGE+SMMU_GR1_CBA2R(0)&&offset<PAGE+SMMU_GR1_CBA2R(CBS))
		return (int)((offset-PAGE-SMMU_GR1_CBA2R(0))/4U);
	return -1;
}

static int write_reg(struct vsmmu*f,uint32_t offset,uint32_t value){
	uint32_t physical;
	int cb=cb_index(offset),error=slot_offset(f,offset,&physical);

	if(error)return error;
	if(s2cr_offset(offset)&&!(value&SMMU_S2CR_TYPE_MASK)&&f->table_mode){
		unsigned bank=value&SMMU_S2CR_CBNDX_MASK;

		if(bank>=CBS||f->banks[bank]<0)return ENOENT;
		value=(value&~SMMU_S2CR_CBNDX_MASK)|(unsigned)f->banks[bank];
	}
	/* The firmware policy is independent of index and CB resolution. */
	if((offset==SMMU_GR0_SMR(1)&&f->deny_smr1&&
	    (value==(SMMU_SMR_VALID|2U)||(f->handoff&&value==0U)))||
	   (offset==SMMU_GR0_S2CR(1)&&f->deny_s2cr1&&
	    ((f->handoff&&value==HANDOFF_FAULT_S2CR(f))||
	     (!f->handoff&&value!=REG(f,physical))))||
	   (cb>=0&&(f->readonly_cbs&BIT(cb)))){
		if(f->handoff&&((offset==SMMU_GR0_SMR(1)&&f->deny_smr1)||
		   (offset==SMMU_GR0_S2CR(1)&&f->deny_s2cr1))){
			f->handoff_rejected=true;
			f->handoff_rejected_reg=offset;
			f->handoff_rejected_value=value;
		}
		return EACCES;
	}
	/* Qualcomm firmware ignores literal FAULT and translates BYPASS/CBNDX=0xff. */
	if(s2cr_offset(offset)&&f->qcom_firmware_quirk){
		if((value&SMMU_S2CR_TYPE_MASK)==SMMU_S2CR_TYPE_FAULT)return 0;
		if((value&SMMU_S2CR_TYPE_MASK)==SMMU_S2CR_TYPE_BYPASS&&
		   (value&SMMU_S2CR_CBNDX_MASK)==SMMU_S2CR_CBNDX_MASK)
			value=(value&~SMMU_S2CR_TYPE_MASK)|SMMU_S2CR_TYPE_FAULT;
	}
	if(cb>=0&&offset==CB((unsigned)cb)+SMMU_CB_FSR&&value==UINT32_MAX)
		value=0;
	/* MMU-500 has read-only zero global configuration fault bits and no bypass VMID. */
	if(offset==SMMU_GR0_SCR0)value&=~(SMMU_SCR0_GCFGFRE|SMMU_SCR0_GCFGFIE|
		(f->clientpd_zero?SMMU_SCR0_CLIENTPD:0U)|
		(f->deny_scr0_exid?SMMU_SCR0_EXIDENABLE:0U));
	if(s2cr_offset(offset)&&(value&SMMU_S2CR_TYPE_MASK)!=0)value&=~SMMU_S2CR_CBNDX_MASK;
	REG(f,physical)=value;
	return 0;
}

static uint32_t mmio_read(void*data,uint32_t offset){
	struct vsmmu*f=data;
	int slot=stream_index(offset),cb=cb_index(offset);
	uint32_t value;

	if(slot>=(int)guest_slot_count(f))f->unknown_slot_access=true;
	if(slot>=0&&f->handoff){
		uint32_t attempted=s2cr_offset(offset)?f->restore_s2cr_attempted:f->restore_smr_attempted;
		uint32_t readable=s2cr_offset(offset)?f->handoff_s2cr_readable:f->handoff_smr_readable;

		if(slot>=(int)guest_slot_count(f)||
			(!(attempted&BIT(slot))&&!(readable&BIT(slot))))
			f->unexpected_handoff_read=true;
		else if(readable&BIT(slot)) {
			if(s2cr_offset(offset))
				f->handoff_s2cr_readable&=~BIT(slot);
			else
				f->handoff_smr_readable&=~BIT(slot);
		}
	}
	if(read_reg(f,offset,&value))return UINT32_MAX;
	if(offset==SMMU_GR0_GFSR){
		f->gfsr_reads++;
		f->gfsr_sequence=f->sequence;
	}
	/* Clearing the faults leaves the read-only format field. */
	if(cb>=0&&offset==CB((unsigned)cb)+SMMU_CB_FSR)value|=SMMU_FSR_FORMAT_AARCH64;
	return value;
}

static void mmio_write_word(struct vsmmu*f,uint32_t offset,uint32_t value){
	int slot=stream_index(offset),cb=cb_index(offset);
	bool s2cr=s2cr_offset(offset);

	f->sequence++;
	if(slot>=(int)guest_slot_count(f)){
		f->unknown_slot_access=true;
		return;
	}
	if(f->handoff&&cb>=0&&
	   (offset==CB((unsigned)cb)+SMMU_CB_TTBR0||
	    offset==CB((unsigned)cb)+SMMU_CB_TTBR1))f->wrote_handoff_ttbr=true;
	if(f->handoff&&cb>=0&&cb<SMMU_MAX_CONTEXTS){
		if(offset==CB((unsigned)cb)+SMMU_CB_SCTLR)
			f->handoff_cb_writes[cb]|=HANDOFF_CB_SCTLR;
		else if(offset==CB((unsigned)cb)+SMMU_CB_FSR)
			f->handoff_cb_writes[cb]|=HANDOFF_CB_FSR;
		else if(offset==PAGE+SMMU_GR1_CBAR((unsigned)cb))
			f->handoff_cb_writes[cb]|=HANDOFF_CB_CBAR;
	}
	if(offset==SMMU_GR0_SCR0&&f->handoff){
		if(value==incoming_scr0)f->wrote_incoming_scr0=true;
		if(value&SMMU_SCR0_CLIENTPD)f->clientpd=true;
	}
	if(f->handoff&&slot>=0&&slot<(int)ARRAY_SIZE(incoming_smr)&&
	   value==(s2cr?incoming_s2cr[slot]:incoming_smr[slot])){
		/* Readback can detect a dropped restore write. */
		if(s2cr)f->restore_s2cr_attempted|=BIT(slot);
		else f->restore_smr_attempted|=BIT(slot);
		if(offset==f->reject_restore_reg){
			f->restore_rejected=true;
			return;
		}
	}
	if(f->handoff&&slot>=0&&slot<(int)SLOTS){
		if(s2cr)f->handoff_s2cr_readable|=BIT(slot);
		else f->handoff_smr_readable|=BIT(slot);
	}
	if(write_reg(f,offset,value))return;
	if(f->arm_attach_flush_failure&&offset==SMMU_GR0_S2CR(1)){
		f->sync_stuck=true;
		f->deny_s2cr1=true;
	}
	if(slot>=0)f->route_write=f->sequence;
	if(offset==SMMU_GR0_TLBIALLNSNH)f->invalidate=f->sequence;
	if(offset==SMMU_GR0_TLBGSYNC){
		f->sync=f->sequence;
		f->sync_count++;
	}
}

static void mmio_write(void*data,uint32_t offset,uint64_t value,size_t size){
	struct vsmmu*f=data;

	mmio_write_word(f,offset,(uint32_t)value);
	if(size==sizeof(uint64_t))mmio_write_word(f,offset+4U,(uint32_t)(value>>32));
}

static const struct smmu_test_mmio mmio={.read=mmio_read,.write=mmio_write};
static const driver client_driver={.features.private_iommu=true};

static int fixture_tree(struct vsmmu*f){
	const fdt32_t gpu_specs[]={cpu_to_fdt32(1),0,0,cpu_to_fdt32(1),cpu_to_fdt32(1),0};
	const fdt32_t gmu_spec[]={cpu_to_fdt32(1),cpu_to_fdt32(5),0};
	int node;

	f->tree=f->dt;
	if(fdt_create_empty_tree(f->tree,sizeof(f->dt))||
	   (node=fdt_add_subnode(f->tree,0,"iommu"))<0||
	   fdt_setprop_string(f->tree,node,"compatible","qcom,adreno-smmu")||
	   fdt_setprop_u32(f->tree,node,"phandle",1)||
	   fdt_setprop_u32(f->tree,node,"#iommu-cells",2)||
	   (node=fdt_add_subnode(f->tree,0,"gpu"))<0||
	   fdt_setprop_string(f->tree,node,"compatible","qcom,adreno")||
	   fdt_setprop(f->tree,node,"iommus",gpu_specs,sizeof(gpu_specs))||
	   (node=fdt_add_subnode(f->tree,0,"gmu"))<0||
	   fdt_setprop_string(f->tree,node,"compatible","qcom,adreno-gmu")||
	   fdt_setprop(f->tree,node,"iommus",gmu_spec,sizeof(gmu_spec)))return EINVAL;
	f->provider.of=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/iommu")};
	f->gpu.of=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/gpu")};
	f->gmu.of=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/gmu")};
	return 0;
}

static int fixture_specs(struct vsmmu*f,device*consumer,iommu_fwspec*specs,unsigned count){
	if(of_count_phandle_with_args(&consumer->of,"iommus","#iommu-cells")!=(int)count)return EINVAL;
	for(unsigned i=0;i<count;i++){
		of_phandle_args ref;
		int error=of_parse_phandle_with_args(&consumer->of,"iommus","#iommu-cells",(int)i,&ref);

		if(error)return error;
		if(ref.node.node!=f->provider.of.node||ref.args_count!=2)return EINVAL;
		specs[i]=(iommu_fwspec){.args_count=2,.args={ref.args[0],ref.args[1]}};
	}
	return 0;
}

static struct vsmmu*fixture(void){
	struct vsmmu*f=zalloc(sizeof(*f));

	if(!f)return NULL;
	if(fixture_tree(f)){
		free(f);
		return NULL;
	}
	f->gpu.driver=f->gmu.driver=&client_driver;
	memcpy(f->provider.id,"gpu-smmu",sizeof("gpu-smmu"));
	memcpy(f->gpu.id,"gpu",sizeof("gpu"));
	memcpy(f->gmu.id,"gmu",sizeof("gmu"));
	f->provider.data=&f->hw;
	f->hw.dev=&f->provider;
	f->hw.profile=&arm_smmu_profile_qcom_v2;
	f->hw.base=(uint8_t*)f->regs;
	f->hw.size=sizeof(f->regs);
	f->hw.test_mmio=&mmio;
	f->hw.test_data=f;
	f->hw.provider=(iommu_provider){.dev=&f->provider,.iommu_cells=2,.private=&f->hw};
	mutex_init(&f->hw.lock,"vsmmu");
	REG(f,SMMU_GR0_ID0)=SMMU_ID0_S1TS|SMMU_ID0_SMS|SMMU_ID0_EXIDS|SLOTS;
	REG(f,SMMU_GR0_ID1)=CBS;
	REG(f,SMMU_GR0_ID2)=SMMU_ID2_PTFS_4K|(5U<<8)|(5U<<4);
	REG(f,SMMU_GR0_SCR0)=incoming_scr0;
	for(unsigned i=0;i<SLOTS;i++){
		f->slots[i]=-1;
		REG(f,SMMU_GR0_S2CR(i))=SMMU_S2CR_TYPE_BYPASS;
	}
	REG(f,SMMU_GR0_S2CR(3))=0x03000018U;
	for(unsigned i=0;i<CBS;i++)f->banks[i]=-1;
	for(unsigned i=0;i<ARRAY_SIZE(incoming_smr);i++){
		unsigned cb=incoming_s2cr[i];

		REG(f,SMMU_GR0_SMR(i))=incoming_smr[i];
		REG(f,SMMU_GR0_S2CR(i))=cb;
		REG(f,CB(cb)+SMMU_CB_SCTLR)=SMMU_SCTLR_M;
		REG(f,CB(cb)+SMMU_CB_TTBR0)=cb*PAGE;
	}
	return f;
}

/* The contexts of the incoming matches are off: the probe resets such matches, and keeps live ones. */
static void incoming_stale(struct vsmmu*f){
	for(unsigned i=0;i<ARRAY_SIZE(incoming_s2cr);i++)
		REG(f,CB(incoming_s2cr[i])+SMMU_CB_SCTLR)=0;
}

struct results{unsigned passed,failed;};

static void check(struct results*r,bool pass,const char*name){
	if(pass){
		r->passed++;
		log_debug("PASS: %s",name);
	}else{
		r->failed++;
		log_error("FAIL: %s",name);
	}
}

static void check_unknown_slots(struct results*r,struct vsmmu*f,const char*name){
	check(r,!f->unknown_slot_access,name);
	f->unknown_slot_access=false;
}

static void check_handoff_access(struct results*r,struct vsmmu*f,const char*name){
	check(r,!f->unknown_slot_access&&!f->unexpected_handoff_read,name);
	f->unknown_slot_access=f->unexpected_handoff_read=false;
}

static bool windows_scan(struct vsmmu*f){
	uint32_t value;
	unsigned count=guest_slot_count(f);

	if(count!=SLOTS)return false;
	for(unsigned i=0;i<count;i++)
		if(read_reg(f,SMMU_GR0_SMR(i),&value)||
		   read_reg(f,SMMU_GR0_S2CR(i),&value))return false;
	return true;
}

static uint32_t stream_route(struct vsmmu*f,unsigned sid)
{
	for(unsigned slot=0;slot<guest_slot_count(f);slot++){
		uint32_t smr=REG(f,SMMU_GR0_SMR(slot));
		uint32_t s2cr=REG(f,SMMU_GR0_S2CR(slot));
		bool valid=f->hw.extended_ids?(s2cr&SMMU_S2CR_EXIDVALID)!=0:
			(smr&SMMU_SMR_VALID)!=0;
		uint16_t id=(uint16_t)(smr&f->hw.streamid_mask);
		uint16_t mask=(uint16_t)((smr>>16)&f->hw.smr_mask_mask);

		if(valid&&!((sid^id)&~mask))return s2cr&SMMU_S2CR_TYPE_MASK;
	}
	return REG(f,SMMU_GR0_SCR0)&SMMU_SCR0_USFCFG?
		SMMU_S2CR_TYPE_FAULT:SMMU_S2CR_TYPE_BYPASS;
}

static void model_restore_readback(struct results*r,struct vsmmu*f){
	const uint32_t smr1=SMMU_GR0_SMR(1),s2cr1=SMMU_GR0_S2CR(1);
	const uint32_t changed_smr=SMMU_SMR_VALID|2U;

	f->handoff=true;
	f->reject_restore_reg=smr1;
	REG(f,smr1)=changed_smr;
	mmio_write_word(f,smr1,incoming_smr[1]);
	check(r,f->restore_rejected&&mmio_read(f,smr1)==changed_smr&&!f->unexpected_handoff_read,
	      "readback exposes a rejected SMR1 restore");
	(void)mmio_read(f,s2cr1);
	check(r,f->unexpected_handoff_read,"handoff rejects a read of a register without a restore attempt");
	f->unexpected_handoff_read=false;
	f->restore_rejected=false;
	f->reject_restore_reg=s2cr1;
	REG(f,s2cr1)=0U;
	mmio_write_word(f,s2cr1,incoming_s2cr[1]);
	check(r,f->restore_rejected&&!mmio_read(f,s2cr1)&&!f->unexpected_handoff_read,
	      "readback exposes a rejected S2CR1 restore");
	mmio_write_word(f,SMMU_GR0_SMR(SLOTS),REG(f,SMMU_GR0_SMR(SLOTS)));
	check(r,f->unknown_slot_access,"handoff detects a write to an unknown slot even without a value change");
	f->handoff=false;
	f->reject_restore_reg=0;
	f->unknown_slot_access=false;
	REG(f,smr1)=incoming_smr[1];
	REG(f,s2cr1)=incoming_s2cr[1];
}

/*
 * What the probe decides from the incoming routes before touching a slot.
 * The GPU SMMU has no qcom,handoff-smrs; the apps-like one declares a
 * bootloader stream, which covers no route, one or all three, or none.
 */
enum previous_smmu{PREVIOUS_GPU,PREVIOUS_APPS_COVERED,PREVIOUS_APPS_PARTLY,PREVIOUS_APPS_OUTSIDE,PREVIOUS_APPS_UNDECLARED};
enum previous_state{PREVIOUS_LIVE,PREVIOUS_STALE,PREVIOUS_COLD};

static void previous_system_case(struct results*r,enum previous_smmu smmu,enum previous_state state,
	bool expected,const char*name){
	/* SID 0x800 alone, SID 5, or SIDs 0, 1 and 5 under one mask. */
	const fdt32_t outside[]={cpu_to_fdt32(0x800U),cpu_to_fdt32(0x2U)};
	const fdt32_t partly[]={cpu_to_fdt32(0x5U),cpu_to_fdt32(0x0U)};
	const fdt32_t covered[]={cpu_to_fdt32(0x0U),cpu_to_fdt32(0x7U)};
	const fdt32_t*declared=smmu==PREVIOUS_APPS_COVERED?covered:smmu==PREVIOUS_APPS_PARTLY?partly:outside;
	unsigned expected_declared=smmu==PREVIOUS_APPS_PARTLY,marked=0;
	arm_smmu_stream streams[SLOTS]={0};
	smmu_previous_system found;
	struct vsmmu*f=fixture();
	bool kept;
	int node;

	if(!f){
		check(r,false,name);
		return;
	}
	f->hw.stream_match=true;
	f->hw.num_mapping_groups=SLOTS;
	f->hw.num_context_banks=CBS;
	f->hw.extended_ids_supported=true;
	f->hw.streamid_mask=SMMU_LEGACY_STREAMID_MASK;
	f->hw.smr_mask_mask=SMMU_LEGACY_STREAMID_MASK;
	/* Context bank n sits at CB(n): two global pages, then 4 KiB banks. */
	f->hw.pgshift=12;
	f->hw.numpage=2;
	for(unsigned i=0;i<ARRAY_SIZE(incoming_s2cr);i++){
		if(state==PREVIOUS_STALE)
			REG(f,CB(incoming_s2cr[i])+SMMU_CB_SCTLR)=0;
		if(state==PREVIOUS_COLD){
			REG(f,SMMU_GR0_SMR(i))=0;
			REG(f,SMMU_GR0_S2CR(i))=SMMU_S2CR_TYPE_BYPASS;
			REG(f,CB(incoming_s2cr[i])+SMMU_CB_SCTLR)=0;
		}
	}
	if(state==PREVIOUS_COLD)
		REG(f,SMMU_GR0_SCR0)=incoming_scr0|SMMU_SCR0_CLIENTPD;
	node=fdt_path_offset(f->tree,"/iommu");
	if(smmu!=PREVIOUS_GPU&&
	   (node<0||fdt_setprop_string(f->tree,node,"compatible","qcom,smmu-500")||
	    (smmu!=PREVIOUS_APPS_UNDECLARED&&
	     fdt_setprop(f->tree,node,"qcom,handoff-smrs",declared,sizeof(covered))))){
		check(r,false,name);
		free(f);
		return;
	}
	kept=smmu_previous_system_translating(&f->hw,&found);
	if(kept){
		/* The probe goes on to record each match, the declared one as such. */
		f->hw.previous_system=f->hw.skip_init=true;
		f->hw.streams=streams;
		if(smmu_preserve_firmware_streams(&f->hw)!=ARRAY_SIZE(incoming_smr))kept=false;
		for(unsigned i=0;i<SLOTS;i++)if(streams[i].boot_declared){
			marked++;
			if(streams[i].id!=5U)kept=false;
		}
		f->hw.streams=NULL;
	}
	check(r,kept==expected&&!f->unknown_slot_access&&
	      (!kept||(marked==expected_declared&&found.streams==ARRAY_SIZE(incoming_smr)-expected_declared&&
	       found.contexts==ARRAY_SIZE(incoming_s2cr)-expected_declared&&
	       !strcmp(found.sids,expected_declared?"0,0x1":"0x5,0,0x1"))),name);
	free(f);
}

static int model_selftest(void){
	struct vsmmu*f=fixture();
	struct results r={0};
	iommu_fwspec gpu_specs[2],gmu_spec;
	uint32_t value;

	if(!f)return ENOMEM;
	check(&r,!fixture_specs(f,&f->gpu,gpu_specs,ARRAY_SIZE(gpu_specs))&&
	      !fixture_specs(f,&f->gmu,&gmu_spec,1U)&&
	      !gpu_specs[0].args[0]&&gpu_specs[1].args[0]==1U&&gmu_spec.args[0]==5U&&
	      !gpu_specs[0].args[1]&&!gpu_specs[1].args[1]&&!gmu_spec.args[1],
	      "GPU and GMU bindings resolve to the three firmware stream IDs");
	check(&r,!mmio_read(f,SMMU_GR0_SMR(SLOTS-1U))&&
	      mmio_read(f,SMMU_GR0_S2CR(SLOTS-1U))==SMMU_S2CR_TYPE_BYPASS&&!f->unknown_slot_access,
	      "reads below NUMSMRG are guest-visible");
	check(&r,mmio_read(f,SMMU_GR0_SMR(SLOTS))==UINT32_MAX&&f->unknown_slot_access,
	      "read at NUMSMRG faults and is recorded as unknown");
	f->unknown_slot_access=false;
	mmio_write_word(f,SMMU_GR0_S2CR(SLOTS),SMMU_S2CR_TYPE_FAULT);
	check(&r,f->unknown_slot_access&&!REG(f,SMMU_GR0_S2CR(SLOTS)),
	      "write at NUMSMRG is rejected and recorded as unknown");
	f->unknown_slot_access=false;
	check(&r,windows_scan(f)&&!read_reg(f,SMMU_GR0_SMR(3),&value)&&!value&&
	      !read_reg(f,SMMU_GR0_S2CR(3),&value)&&value==0x03000018U,
	      "identity scan reads invalid SMR and physical CB above the guest count");
	check(&r,!write_reg(f,SMMU_GR0_SMR(1),SMMU_SMR_VALID|2U)&&
	      !read_reg(f,SMMU_GR0_SMR(1),&value)&&value==(SMMU_SMR_VALID|2U),
	      "Windows SID 2 write can succeed at SMR1");
	REG(f,SMMU_GR0_SMR(1))=incoming_smr[1];
	/* The observed SMR1 fault supplies the outcome, not the EL2 predicate. */
	f->deny_smr1=true;
	check(&r,write_reg(f,SMMU_GR0_SMR(1),SMMU_SMR_VALID|2U)==EACCES&&
	      !read_reg(f,SMMU_GR0_SMR(1),&value)&&value==incoming_smr[1],
	      "Windows SID 2 write can fault at SMR1 after GPU use");
	REG(f,SMMU_GR0_SCR0)&=~SMMU_SCR0_USFCFG;
	check(&r,stream_route(f,0x7fU)==SMMU_S2CR_TYPE_BYPASS,
		"unmatched streams bypass while USFCFG is clear");
	REG(f,SMMU_GR0_SCR0)|=SMMU_SCR0_USFCFG;
	check(&r,stream_route(f,0x7fU)==SMMU_S2CR_TYPE_FAULT,
		"USFCFG makes unmatched streams fault closed");
	model_restore_readback(&r,f);
	f->table_mode=true;
	f->slots[0]=3;
	f->slots[1]=2;
	f->banks[0]=3;
	REG(f,SMMU_GR0_ID0)--;
	check(&r,!read_reg(f,SMMU_GR0_SMR(0),&value)&&!value&&
	      read_reg(f,SMMU_GR0_S2CR(0),&value)==ENOENT&&
	      read_reg(f,SMMU_GR0_SMR(2),&value)==ENOENT&&
	      write_reg(f,SMMU_GR0_SMR(2),SMMU_SMR_VALID)==ENOENT&&
	      read_reg(f,SMMU_GR0_S2CR(SLOTS-1U),&value)==ERANGE,
	      "table misses reject access and an S2CR CB miss can follow a readable SMR");
	check(&r,!read_reg(f,SMMU_GR0_S2CR(1),&value)&&!value&&
	      !write_reg(f,SMMU_GR0_S2CR(0),0U)&&REG(f,SMMU_GR0_S2CR(3))==3U&&
	      write_reg(f,SMMU_GR0_S2CR(0),1U)==ENOENT&&
	      !write_reg(f,SMMU_GR0_S2CR(0),SMMU_S2CR_TYPE_FAULT|24U)&&
	      !read_reg(f,SMMU_GR0_S2CR(0),&value)&&value==SMMU_S2CR_TYPE_FAULT,
	      "table mode translates CBs in both directions only for translate S2CRs");
	f->deny_s2cr1=true;
	f->readonly_cbs=BIT(3);
	check(&r,!write_reg(f,SMMU_GR0_S2CR(1),0U)&&
	      write_reg(f,SMMU_GR0_S2CR(1),SMMU_S2CR_TYPE_BYPASS)==EACCES&&
	      write_reg(f,CB(3)+SMMU_CB_SCTLR,0U)==EACCES&&
	      !write_reg(f,CB(0)+SMMU_CB_SCTLR,SMMU_SCTLR_M),
	      "policy can reject changed S2CRs and firmware CB writes");
	free(f);
	previous_system_case(&r,PREVIOUS_GPU,PREVIOUS_LIVE,true,
		"a GPU SMMU a previous system left translating keeps its mappings");
	previous_system_case(&r,PREVIOUS_GPU,PREVIOUS_STALE,false,
		"stale GPU matches whose contexts are off are reset");
	previous_system_case(&r,PREVIOUS_GPU,PREVIOUS_COLD,false,
		"a cold-booted GPU SMMU is reset as before");
	previous_system_case(&r,PREVIOUS_APPS_COVERED,PREVIOUS_LIVE,false,
		"streams qcom,handoff-smrs declares are the bootloader's, not a previous system's");
	previous_system_case(&r,PREVIOUS_APPS_OUTSIDE,PREVIOUS_LIVE,true,
		"live streams outside qcom,handoff-smrs are a previous system's and are kept");
	previous_system_case(&r,PREVIOUS_APPS_PARTLY,PREVIOUS_LIVE,true,
		"only the stream qcom,handoff-smrs declares is marked as the boot display's");
	previous_system_case(&r,PREVIOUS_APPS_UNDECLARED,PREVIOUS_LIVE,false,
		"without qcom,handoff-smrs a boot display is not taken for a previous system's");
	previous_system_case(&r,PREVIOUS_APPS_OUTSIDE,PREVIOUS_COLD,false,
		"a cold-booted apps SMMU is reset as before");
	log_info("Virtual SMMU model: %u passed, %u failed",r.passed,r.failed);
	return r.failed?EIO:0;
}

static bool constructed_streams(struct vsmmu*f,unsigned gpu_cb,unsigned gmu_cb){
	const unsigned contexts[]={gmu_cb,gpu_cb,gpu_cb};

	for(unsigned i=0;i<CONSUMER_STREAMS;i++){
		arm_smmu_stream*stream=&f->hw.streams[i];
		uint32_t expected_smr=((uint32_t)consumer_masks[i]<<16)|consumer_ids[i];
		uint32_t expected_s2cr=contexts[i];

		if(!f->hw.extended_ids)expected_smr|=SMMU_SMR_VALID;
		if(f->hw.profile->s2cr_shcfg)expected_s2cr|=SMMU_S2CR_SHCFG_NSH;
		if(f->hw.extended_ids)expected_s2cr|=SMMU_S2CR_EXIDVALID;
		if(!stream->valid||stream->firmware||stream->refs!=1U||
			stream->id!=consumer_ids[i]||stream->mask!=consumer_masks[i]||
			stream->context_bank!=contexts[i]||
			REG(f,SMMU_GR0_SMR(i))!=expected_smr||
			(REG(f,SMMU_GR0_S2CR(i))&
			 (SMMU_S2CR_TYPE_MASK|SMMU_S2CR_SHCFG_NSH|
			  SMMU_S2CR_EXIDVALID|SMMU_S2CR_CBNDX_MASK))!=expected_s2cr)return false;
	}
	return true;
}

static bool handoff_context_writes(struct vsmmu*f,unsigned gpu_cb,unsigned gmu_cb){
	bool allowed[SMMU_MAX_CONTEXTS]={0};

	if(gpu_cb>=SMMU_MAX_CONTEXTS||gmu_cb>=SMMU_MAX_CONTEXTS)return false;
	for(unsigned cb=0;cb<SMMU_MAX_CONTEXTS;cb++)
		allowed[cb]=f->hw.context_owned[cb];
	for(unsigned i=0;i<CONSUMER_STREAMS;i++)
		if(f->hw.streams[i].handoff_context_valid){
			unsigned cb=f->hw.streams[i].handoff_context;

			if(cb>=SMMU_MAX_CONTEXTS)return false;
			allowed[cb]=true;
		}
	for(unsigned cb=0;cb<SMMU_MAX_CONTEXTS;cb++)
		if(f->handoff_cb_writes[cb]&&!allowed[cb])return false;
	return (f->handoff_cb_writes[gpu_cb]&
		(HANDOFF_CB_SCTLR|HANDOFF_CB_FSR|HANDOFF_CB_CBAR))==
		(HANDOFF_CB_SCTLR|HANDOFF_CB_FSR|HANDOFF_CB_CBAR)&&
		(f->handoff_cb_writes[gmu_cb]&
		 (HANDOFF_CB_SCTLR|HANDOFF_CB_FSR|HANDOFF_CB_CBAR))==
		(HANDOFF_CB_SCTLR|HANDOFF_CB_FSR|HANDOFF_CB_CBAR);
}

static bool constructed_handoff(struct vsmmu*f){
	for(unsigned i=0;i<CONSUMER_STREAMS;i++){
		arm_smmu_stream*stream=&f->hw.streams[i];
		unsigned cb;

		if(!stream->handed_over)return false;
		if(!stream->handoff_context_valid){
			if(REG(f,SMMU_GR0_SMR(i))||
				(REG(f,SMMU_GR0_S2CR(i))&SMMU_S2CR_TYPE_MASK)!=
				SMMU_S2CR_TYPE_FAULT)return false;
			continue;
		}
		cb=stream->handoff_context;
		if(cb>=f->hw.num_context_banks||
			cb==stream->context_bank||
			(REG(f,SMMU_GR0_S2CR(i))&SMMU_S2CR_TYPE_MASK)||
			(REG(f,SMMU_GR0_S2CR(i))&SMMU_S2CR_CBNDX_MASK)!=cb||
			(f->handoff_cb_writes[cb]&
			 (HANDOFF_CB_SCTLR|HANDOFF_CB_FSR|HANDOFF_CB_CBAR))!=
			 (HANDOFF_CB_SCTLR|HANDOFF_CB_FSR|HANDOFF_CB_CBAR)||
			(REG(f,CB(cb)+SMMU_CB_SCTLR)&SMMU_SCTLR_M)||
			(REG(f,PAGE+SMMU_GR1_CBAR(cb))&SMMU_CBAR_TYPE_MASK)!=
			SMMU_CBAR_TYPE_S1_TRANS_S2_BYPASS)return false;
	}
	for(unsigned i=CONSUMER_STREAMS;i<guest_slot_count(f);i++)
		if(REG(f,SMMU_GR0_SMR(i))||
			(REG(f,SMMU_GR0_S2CR(i))&SMMU_S2CR_TYPE_MASK)!=SMMU_S2CR_TYPE_FAULT)return false;
	return true;
}

static int release_provider_probe(device*dev){
	arm_smmu_hw*hw=dev->data;

	hw->provider.dev=dev;
	hw->provider.ops=&smmu_ops;
	return iommu_provider_register(&hw->provider);
}

static int release_provider_remove(device*dev){
	arm_smmu_hw*hw=dev->data;

	return iommu_provider_unregister(&hw->provider);
}

static const driver release_provider={
	.id="vsmmu-provider",.name="Virtual SMMU release provider",
	.type=DRIVER_GENERIC,.probe=release_provider_probe,.remove=release_provider_remove,
};

static int release_fixture_start(struct vsmmu*f,device**out){
	device*provider=device_create_by_driver(&release_provider);
	int error;

	if(!provider)return ENOMEM;
	provider->data=&f->hw;
	provider->of=f->provider.of;
	memcpy(provider->id,"vsmmu-provider",sizeof("vsmmu-provider"));
	f->hw.dev=provider;
	if((error=device_register(drv_system,provider))!=0)return error;
	if((error=driver_call_probe(provider))!=0){
		device_unregister(provider);
		return error;
	}
	*out=provider;
	return 0;
}

static int release_translator_stop(device*dev){
	return smmu_test_handoff_stop(dev->data);
}

static int stop_transaction(struct results*r){
	struct vsmmu*f=fixture();
	device_dma_handoff translator={0};
	device_handoff_plan*plan=NULL;
	device*provider=NULL;
	const char*failed;
	int error,first_error=0;

	if(!f)return ENOMEM;
	if((error=smmu_test_probe_config(&f->hw))!=0)goto out;
	if((error=release_fixture_start(f,&provider))!=0)goto out;
	error=device_dma_handoff_register_translator(&translator,provider,release_translator_stop);
	if(error)goto unregister;
	plan=device_handoff_prepare();
	check(r,plan&&!device_handoff_drain(plan),"prepare and drain the translator transaction");
	if(!plan){
		error=errno;
		goto unregister_handoff;
	}
	if(device_handoff_get_state(plan)!=DEVICE_HANDOFF_DRAINED){
		error=EIO;
		goto unregister_handoff;
	}
	f->sync=f->sync_count=f->gfsr_reads=f->gfsr_sequence=0;
	f->sync_stuck=true;
	smmu_fault_init(&f->hw);
	f->hw.fault_stopping=true;
	error=device_handoff_stop(plan);
	failed=device_handoff_stop_failure(plan,&first_error);
	check(r,error==ETIMEDOUT&&f->sync_count==1,"translator stop returns its only global sync failure");
	check(r,failed&&!strcmp(failed,"vsmmu-provider")&&first_error==ETIMEDOUT,
	      "translator transaction records the participant and first error");
	check(r,device_handoff_get_state(plan)==DEVICE_HANDOFF_STOPPING,
	      "translator timeout never reaches STOPPED");
	check(r,f->gfsr_reads==1&&f->gfsr_sequence>=f->sync,
	      "translator stop takes the final forced GFRE sample after flush");
	check(r,!f->hw.configured&&port_closed(f),
	      "translator timeout leaves unmatched streams faulting");
	/* Terminal transactions stay registered until this test kernel exits. */
	return 0;
unregister_handoff:
	if(plan)(void)device_handoff_destroy(plan);
	(void)device_dma_handoff_unregister(&translator);
unregister:
	device_unregister(provider);
out:
	free(f->hw.streams);
	free(f);
	return error;
}

static int release_transaction(struct results*r){
	struct vsmmu*f=fixture();
	device_dma_handoff handoff={0},translator={0};
	device_handoff_plan*plan=NULL;
	device_dma_handoff_mode saved_mode;
	device*provider=NULL;
	iommu_ops optional_ops;
	const char*failed;
	int error,first_error=0;

	if(!f)return ENOMEM;
	if((error=smmu_test_probe_config(&f->hw))!=0)goto out;
	if((error=release_fixture_start(f,&provider))!=0)goto out;
	error=device_dma_handoff_register_translator(&translator,provider,release_translator_stop);
	if(error)goto unregister;
	if((error=iommu_attach_device(&f->gmu))!=0)goto unregister_translator;
	if((error=device_dma_handoff_register(&handoff,&f->gmu,NULL))!=0)goto detach;
	f->gmu.dma_handoff_retained=true;
	f->sync=f->sync_count=0;
	error=handoff.participant.ops->stop(&handoff.participant,&handoff);
	check(r,!error&&f->gmu.dma_stopped&&f->sync_count,
	      "normal consumer release stops DMA and completes translation handoff");
	saved_mode=device_dma_handoff_get_mode();
	device_dma_handoff_set_mode(DEVICE_DMA_HANDOFF_UNMAP);
	f->gmu.dma_handoff_retained=false;
	f->sync=f->sync_count=0;
	error=handoff.participant.ops->stop(&handoff.participant,&handoff);
	check(r,!error&&!f->sync_count,"UNMAP allows a nonretained consumer to exit before release");
	device_dma_handoff_set_mode(saved_mode);
	optional_ops=smmu_ops;
	optional_ops.handoff_release=NULL;
	f->hw.provider.ops=&optional_ops;
	f->gmu.dma_stopped=false;
	f->sync=f->sync_count=0;
	error=handoff.participant.ops->stop(&handoff.participant,&handoff);
	f->hw.provider.ops=&smmu_ops;
	check(r,error==ENOTSUP&&f->gmu.dma_stopped&&!f->sync_count,
	      "an unsupported optional release interface returns its error");
	f->gmu.dma_handoff_retained=true;
	f->gmu.dma_stopped=false;
	f->sync=f->sync_count=0;
	f->sync_stuck=true;
	plan=device_handoff_prepare();
	check(r,plan&&!device_handoff_drain(plan),"prepare and drain the retained consumer transaction");
	if(!plan){
		error=errno;
		goto unregister_handoff;
	}
	if(device_handoff_get_state(plan)!=DEVICE_HANDOFF_DRAINED){
		error=EIO;
		goto unregister_handoff;
	}
	error=device_handoff_stop(plan);
	failed=device_handoff_stop_failure(plan,&first_error);
	check(r,error==ETIMEDOUT&&f->sync_count==1,"retained consumer release returns its sync timeout");
	check(r,failed&&!strcmp(failed,"gmu")&&first_error==ETIMEDOUT,
	      "consumer transaction records the participant and first error");
	check(r,device_handoff_get_state(plan)==DEVICE_HANDOFF_STOPPING,
	      "consumer release timeout never reaches STOPPED");
	check(r,f->gmu.dma_stopped,"DMA stop is distinct from translation handoff completion");
	/* Terminal transactions stay registered until this test kernel exits. */
	return 0;
unregister_handoff:
	if(plan)(void)device_handoff_destroy(plan);
	(void)device_dma_handoff_unregister(&handoff);
detach:
	(void)iommu_detach_device(&f->gmu);
unregister_translator:
	(void)device_dma_handoff_unregister(&translator);
unregister:
	device_unregister(provider);
out:
	free(f->hw.streams);
	free(f);
	return error;
}

static int stop_transaction_selftest(void){
	struct results r={0};
	int error=stop_transaction(&r);

	if(error)log_error("translator transaction fixture failed: %s",strerror(error));
	log_info("Virtual SMMU stop transaction: %u passed, %u failed",r.passed,r.failed);
	return error?error:(r.failed?EIO:0);
}

static int release_transaction_selftest(void){
	struct results r={0};
	int error=release_transaction(&r);

	if(error)log_error("consumer transaction fixture failed: %s",strerror(error));
	log_info("Virtual SMMU release transaction: %u passed, %u failed",r.passed,r.failed);
	return error?error:(r.failed?EIO:0);
}

static int skip_init_reuse_selftest(struct results*r)
{
	struct vsmmu*f=fixture();
	iommu_fwspec gpu_specs[2];
	iommu_domain*domain=NULL;
	unsigned cb=0;
	int error;
	bool attached=false;

	if(!f)return ENOMEM;
	f->hw.skip_init=true;
	REG(f,SMMU_GR0_SCR0)=SMMU_SCR0_CLIENTPD|SMMU_SCR0_USFCFG;
	REG(f,SMMU_GR0_SMR(0))=SMMU_SMR_VALID;
	REG(f,SMMU_GR0_S2CR(0))=0U;
	REG(f,CB(0)+SMMU_CB_SCTLR)=SMMU_SCTLR_M;
	REG(f,CB(0)+SMMU_CB_TTBR0)=0xfeed0000U;
	for(unsigned slot=1;slot<CONSUMER_STREAMS;slot++){
		REG(f,SMMU_GR0_SMR(slot))=0;
		REG(f,SMMU_GR0_S2CR(slot))=SMMU_S2CR_TYPE_BYPASS;
	}
	if((error=fixture_specs(f,&f->gpu,gpu_specs,ARRAY_SIZE(gpu_specs)))!=0)goto out;
	if((error=smmu_test_probe_config(&f->hw))!=0)goto out;
	check(r,(REG(f,SMMU_GR0_SCR0)&(SMMU_SCR0_CLIENTPD|SMMU_SCR0_USFCFG))==
		(SMMU_SCR0_CLIENTPD|SMMU_SCR0_USFCFG),
		"skip-init probe preserves the incoming client-port and unmatched-stream policy");
	domain=smmu_ops.domain_alloc(&f->hw.provider,&f->gpu,gpu_specs,
		ARRAY_SIZE(gpu_specs));
	if(!domain){
		error=errno?errno:ENOMEM;
		goto out;
	}
	if((error=smmu_ops.attach_dev(domain,&f->gpu,gpu_specs,ARRAY_SIZE(gpu_specs)))!=0)
		goto out;
	attached=true;
	if((error=smmu_ops.context_bank(domain,&cb))!=0)goto out;
	check(r,cb==0&&!f->hw.streams[0].firmware&&!f->hw.streams[0].saved_s2cr&&
		!(f->hw.context_firmware[0]&BIT(0))&&
		(REG(f,SMMU_GR0_S2CR(0))&SMMU_S2CR_CBNDX_MASK)==cb&&
		(REG(f,CB(cb)+SMMU_CB_SCTLR)&SMMU_SCTLR_M),
		"skip-init takeover constructs an OS context instead of retaining a firmware snapshot");
	if((error=smmu_ops.detach_dev(domain,&f->gpu))!=0)goto out;
	attached=false;
	check(r,(REG(f,SMMU_GR0_S2CR(0))&SMMU_S2CR_TYPE_MASK)==SMMU_S2CR_TYPE_FAULT&&
		REG(f,SMMU_GR0_SMR(0))==0&&
		!(REG(f,CB(cb)+SMMU_CB_SCTLR)&SMMU_SCTLR_M)&&
		!(f->hw.context_firmware[cb/32U]&BIT(cb%32U))&&
		f->hw.context_owned[cb],
		"released skip-init stream faults and disables its reclaimed context");
out:
	if(attached)(void)smmu_ops.detach_dev(domain,&f->gpu);
	if(domain){
		smmu_ops.domain_free(domain);
		check(r,!f->hw.context_owned[cb],
			"domain free releases the reclaimed context after disabling it");
	}
	free(f->hw.streams);
	free(f);
	return error;
}

/* A previous system gave the GPU's streams 0 and 1 a bank each, and the GMU another one. */
static int previous_gpu_banks_selftest(struct results*r)
{
	static const uint32_t banks[CONSUMER_STREAMS]={3U,0U,1U};
	struct vsmmu*f=fixture();
	iommu_fwspec gpu_specs[2],gmu_spec;
	iommu_domain*domain=NULL,*gmu=NULL;
	arm_smmu_stream*streams;
	unsigned cb=UINT_MAX;
	int error;

	if(!f)return ENOMEM;
	incoming_stale(f);
	for(unsigned slot=0;slot<CONSUMER_STREAMS;slot++){
		REG(f,SMMU_GR0_S2CR(slot))=banks[slot];
		REG(f,CB(banks[slot])+SMMU_CB_SCTLR)=SMMU_SCTLR_M;
		REG(f,CB(banks[slot])+SMMU_CB_TTBR0)=0xfeed0000U;
	}
	if((error=fixture_specs(f,&f->gpu,gpu_specs,ARRAY_SIZE(gpu_specs)))!=0)goto out;
	if((error=smmu_test_probe_config(&f->hw))!=0)goto out;
	domain=smmu_ops.domain_alloc(&f->hw.provider,&f->gpu,gpu_specs,ARRAY_SIZE(gpu_specs));
	if(!domain){
		error=errno?errno:ENOMEM;
		goto out;
	}
	error=smmu_ops.attach_dev(domain,&f->gpu,gpu_specs,ARRAY_SIZE(gpu_specs));
	streams=f->hw.streams;
	check(r,!error&&!smmu_ops.context_bank(domain,&cb)&&!cb&&
		!streams[1].firmware&&!streams[2].firmware&&
		!(REG(f,SMMU_GR0_S2CR(1))&(SMMU_S2CR_TYPE_MASK|SMMU_S2CR_CBNDX_MASK))&&
		!(REG(f,SMMU_GR0_S2CR(2))&(SMMU_S2CR_TYPE_MASK|SMMU_S2CR_CBNDX_MASK))&&
		REG(f,CB(0)+SMMU_CB_TTBR0)!=0xfeed0000U,
		"the GPU gathers streams a previous system gave a bank each in its own bank");
	check(r,streams[0].firmware&&(REG(f,SMMU_GR0_S2CR(0))&SMMU_S2CR_CBNDX_MASK)==3U&&
		REG(f,CB(3)+SMMU_CB_TTBR0)==0xfeed0000U&&(REG(f,CB(3)+SMMU_CB_SCTLR)&SMMU_SCTLR_M),
		"the GMU keeps the bank the previous system gave it");
	check(r,!(REG(f,CB(1)+SMMU_CB_SCTLR)&SMMU_SCTLR_M)&&!f->hw.context_owned[1]&&f->hw.context_owned[3],
		"the bank the GPU left is turned off and freed");
	if(!error&&!(error=fixture_specs(f,&f->gmu,&gmu_spec,1U)))
		gmu=smmu_ops.domain_alloc(&f->hw.provider,&f->gmu,&gmu_spec,1U);
	check(r,gmu&&((arm_smmu_domain*)gmu->private)->context_bank==1U&&
		REG(f,CB(3)+SMMU_CB_TTBR0)==0xfeed0000U&&(REG(f,CB(3)+SMMU_CB_SCTLR)&SMMU_SCTLR_M),
		"a later domain gets the freed bank, not the GMU's");
	if(!error)error=smmu_ops.detach_dev(domain,&f->gpu);
	else error=0;
out:
	if(gmu)smmu_ops.domain_free(gmu);
	if(domain)smmu_ops.domain_free(domain);
	free(f->hw.streams);
	free(f);
	return error;
}

static int qcom_bypass_probe_selftest(struct results*r)
{
	struct vsmmu*f=fixture();
	int error;

	if(!f)return ENOMEM;
	incoming_stale(f);
	f->qcom_firmware_quirk=true;
	error=smmu_test_probe_config(&f->hw);
	check(r,!error&&f->hw.configured&&f->hw.qcom_bypass_quirk&&
		f->hw.bypass_context_bank==f->hw.num_context_banks-1U&&
		(REG(f,SMMU_GR0_S2CR(SLOTS-1U))&SMMU_S2CR_CBNDX_MASK)==
			f->hw.bypass_context_bank,
		"QCOM bypass probe observes firmware FAULT conversion and enables bypass");
	free(f->hw.streams);
	free(f);
	return error;
}

static int skip_init_shared_context_selftest(struct results*r)
{
	struct vsmmu*f=fixture();
	iommu_fwspec gmu_spec;
	iommu_domain*domain=NULL;
	unsigned cb=0;
	int error;
	bool attached=false;

	if(!f)return ENOMEM;
	f->hw.skip_init=true;
	REG(f,SMMU_GR0_SCR0)=SMMU_SCR0_CLIENTPD|SMMU_SCR0_USFCFG;
	REG(f,SMMU_GR0_SMR(0))=SMMU_SMR_VALID|5U;
	REG(f,SMMU_GR0_S2CR(0))=0U;
	REG(f,SMMU_GR0_SMR(1))=0U;
	REG(f,SMMU_GR0_S2CR(1))=SMMU_S2CR_TYPE_BYPASS;
	REG(f,SMMU_GR0_SMR(2))=SMMU_SMR_VALID|1U;
	REG(f,SMMU_GR0_S2CR(2))=0U;
	REG(f,CB(0)+SMMU_CB_SCTLR)=SMMU_SCTLR_M;
	REG(f,CB(0)+SMMU_CB_TTBR0)=0xfeed0000U;
	if((error=fixture_specs(f,&f->gmu,&gmu_spec,1U))!=0)goto out;
	if((error=smmu_test_probe_config(&f->hw))!=0)goto out;
	domain=smmu_ops.domain_alloc(&f->hw.provider,&f->gmu,&gmu_spec,1U);
	if(!domain){
		error=errno?errno:ENOMEM;
		goto out;
	}
	if((error=smmu_ops.attach_dev(domain,&f->gmu,&gmu_spec,1U))!=0)goto out;
	attached=true;
	if((error=smmu_ops.context_bank(domain,&cb))!=0)goto out;
	check(r,cb!=0&&!f->hw.streams[0].firmware&&
		f->hw.streams[2].firmware&&f->hw.streams[0].context_bank==cb&&
		f->hw.streams[2].context_bank==0&&
		(REG(f,SMMU_GR0_S2CR(0))&SMMU_S2CR_CBNDX_MASK)==cb&&
		(REG(f,SMMU_GR0_S2CR(2))&SMMU_S2CR_CBNDX_MASK)==0&&
		(REG(f,CB(0)+SMMU_CB_TTBR0)==0xfeed0000U&&
		 (REG(f,CB(0)+SMMU_CB_SCTLR)&SMMU_SCTLR_M)&&
		 (f->hw.context_firmware[0]&BIT(0))),
		"skip-init refuses a shared firmware context and allocates a private bank");
	error=0;
out:
	if(attached)(void)smmu_ops.detach_dev(domain,&f->gmu);
	if(domain)smmu_ops.domain_free(domain);
	free(f->hw.streams);
	free(f);
	return error;
}

static int stream_cleanup_failure_selftest(struct results*r)
{
	struct vsmmu*f=fixture();
	iommu_fwspec gpu_specs[2];
	iommu_domain*domain=NULL;
	arm_smmu_attachment*attachment;
	int error;
	bool attached=false;

	if(!f)return ENOMEM;
	if((error=fixture_specs(f,&f->gpu,gpu_specs,ARRAY_SIZE(gpu_specs)))!=0)goto out;
	if((error=smmu_test_probe_config(&f->hw))!=0)goto out;
	domain=smmu_ops.domain_alloc(&f->hw.provider,&f->gpu,gpu_specs,ARRAY_SIZE(gpu_specs));
	if(!domain){
		error=errno?errno:ENOMEM;
		goto out;
	}
	f->arm_attach_flush_failure=true;
	error=smmu_ops.attach_dev(domain,&f->gpu,gpu_specs,ARRAY_SIZE(gpu_specs));
	check(r,error==EIO&&f->hw.failed&&!f->hw.configured&&port_closed(f),
		"rejected attach rollback fails closed and returns its cleanup error");
	f->arm_attach_flush_failure=false;
	f->sync_stuck=false;
	f->deny_s2cr1=false;
	error=smmu_ops.attach_dev(domain,&f->gpu,gpu_specs,ARRAY_SIZE(gpu_specs));
	check(r,error==EIO,"failed rollback keeps the SMMU unavailable to later attach");
	if(!error)(void)smmu_ops.detach_dev(domain,&f->gpu);
	error=0;
	if(domain)smmu_ops.domain_free(domain);
	domain=NULL;
	free(f->hw.streams);
	free(f);

	f=fixture();
	if(!f)return ENOMEM;
	if((error=fixture_specs(f,&f->gpu,gpu_specs,ARRAY_SIZE(gpu_specs)))!=0)goto out;
	if((error=smmu_test_probe_config(&f->hw))!=0)goto out;
	domain=smmu_ops.domain_alloc(&f->hw.provider,&f->gpu,gpu_specs,ARRAY_SIZE(gpu_specs));
	if(!domain){
		error=errno?errno:ENOMEM;
		goto out;
	}
	if((error=smmu_ops.attach_dev(domain,&f->gpu,gpu_specs,ARRAY_SIZE(gpu_specs)))!=0)goto out;
	attached=true;
	f->deny_s2cr1=true;
	error=smmu_ops.detach_dev(domain,&f->gpu);
	check(r,error==EIO&&f->hw.failed&&!f->hw.configured&&port_closed(f),
		"rejected detach cleanup fails closed and returns its write error");
	f->deny_s2cr1=false;
	if(f->hw.attachments){
		attachment=f->hw.attachments;
		f->hw.attachments=NULL;
		free(attachment->slots);
		free(attachment);
	}
	if(domain)((arm_smmu_domain*)domain->private)->attach_refs=0;
	attached=false;
	error=0;
out:
	if(attached)(void)smmu_ops.detach_dev(domain,&f->gpu);
	if(domain)smmu_ops.domain_free(domain);
	free(f->hw.streams);
	free(f);
	return error;
}

static int producer_transaction_mode(struct results*r,device_dma_handoff_mode mode,
	bool exhaust_context)
{
	struct vsmmu*f=fixture();
	device_dma_handoff handoff={0},translator={0};
	device_handoff_plan*plan=NULL;
	device*provider=NULL;
	int error;

	if(!f)return ENOMEM;
	device_dma_handoff_set_mode(mode);
	if((error=smmu_test_probe_config(&f->hw))!=0)goto out;
	if((error=release_fixture_start(f,&provider))!=0)goto out;
	if((error=device_dma_handoff_register_translator(&translator,provider,
		release_translator_stop))!=0)goto unregister;
	if((error=iommu_attach_device(&f->gmu))!=0)goto unregister_translator;
	if((error=device_dma_handoff_register(&handoff,&f->gmu,NULL))!=0)goto detach;
	if(exhaust_context){
		f->gmu.dma_handoff_retained=true;
		for(unsigned cb=0;cb<f->hw.num_context_banks;cb++)
			f->hw.context_owned[cb]=true;
	}
	plan=device_handoff_prepare();
	check(r,plan&&!device_handoff_drain(plan),"producer transaction drains before translator stop");
	if(!plan){
		error=errno;
		goto unregister_handoff;
	}
	if(device_handoff_get_state(plan)!=DEVICE_HANDOFF_DRAINED){
		error=EIO;
		goto unregister_handoff;
	}
	error=device_handoff_stop(plan);
	if(exhaust_context){
		uint32_t s2cr=REG(f,SMMU_GR0_S2CR(0));
		uint32_t scr0=REG(f,SMMU_GR0_SCR0);
		bool closed=error==ENOSPC&&f->gmu.dma_stopped&&!f->hw.configured&&
			port_closed(f)&&(s2cr&SMMU_S2CR_TYPE_MASK)==SMMU_S2CR_TYPE_FAULT;
		if(!closed)log_error("ENOSPC route: stop %d dma_stopped %u configured %u SCR0 %#x S2CR %#x",
			error,f->gmu.dma_stopped,f->hw.configured,scr0,s2cr);
		check(r,closed,"ENOSPC for a retained route fails producer stop closed");
		return 0;
	}
	check(r,!error&&f->gmu.dma_stopped&&
		(REG(f,SMMU_GR0_S2CR(0))&SMMU_S2CR_TYPE_MASK)==SMMU_S2CR_TYPE_FAULT&&
		port_closed(f),
		mode==DEVICE_DMA_HANDOFF_DEFAULT?
		"DEFAULT producer stop leaves the consumer faulting":
		"IDENTITY producer stop leaves the consumer faulting");
	return 0;
unregister_handoff:
	if(plan)(void)device_handoff_destroy(plan);
	(void)device_dma_handoff_unregister(&handoff);
detach:
	(void)iommu_detach_device(&f->gmu);
unregister_translator:
	(void)device_dma_handoff_unregister(&translator);
unregister:
	device_unregister(provider);
out:
	free(f->hw.streams);
	free(f);
	return error;
}

static int producer_transaction_selftest(void)
{
	struct results r={0};
	device_dma_handoff_mode saved=device_dma_handoff_get_mode();
	int error=producer_transaction_mode(&r,DEVICE_DMA_HANDOFF_DEFAULT,false);

	device_dma_handoff_set_mode(saved);
	if(error)log_error("producer transaction fixture failed: %s",strerror(error));
	log_info("Virtual SMMU producer transaction: %u passed, %u failed",r.passed,r.failed);
	return error?error:(r.failed?EIO:0);
}

static int producer_identity_transaction_selftest(void)
{
	struct results r={0};
	device_dma_handoff_mode saved=device_dma_handoff_get_mode();
	int error=producer_transaction_mode(&r,DEVICE_DMA_HANDOFF_IDENTITY,false);

	device_dma_handoff_set_mode(saved);
	if(error)log_error("identity producer transaction fixture failed: %s",strerror(error));
	log_info("Virtual SMMU identity producer transaction: %u passed, %u failed",r.passed,r.failed);
	return error?error:(r.failed?EIO:0);
}

static int producer_enospc_transaction_selftest(void)
{
	struct results r={0};
	device_dma_handoff_mode saved=device_dma_handoff_get_mode();
	int error=producer_transaction_mode(&r,DEVICE_DMA_HANDOFF_DEFAULT,true);

	device_dma_handoff_set_mode(saved);
	if(error)log_error("ENOSPC producer transaction fixture failed: %s",strerror(error));
	log_info("Virtual SMMU ENOSPC producer transaction: %u passed, %u failed",
		r.passed,r.failed);
	return error?error:(r.failed?EIO:0);
}

REGISTER_DRIVER_SELFTEST(vsmmu_stop_transaction,"vsmmu-contract-stop","Virtual SMMU stop transaction",
	stop_transaction_selftest,SELFTEST_EXPLICIT);
REGISTER_DRIVER_SELFTEST(vsmmu_release_transaction,"vsmmu-contract-release","Virtual SMMU release transaction",
	release_transaction_selftest,SELFTEST_EXPLICIT);
REGISTER_DRIVER_SELFTEST(vsmmu_producer_transaction,"vsmmu-contract-producer","Virtual SMMU producer transaction",
	producer_transaction_selftest,SELFTEST_EXPLICIT);
REGISTER_DRIVER_SELFTEST(vsmmu_identity_producer_transaction,"vsmmu-contract-producer-identity",
	"Virtual SMMU identity producer transaction",producer_identity_transaction_selftest,SELFTEST_EXPLICIT);
REGISTER_DRIVER_SELFTEST(vsmmu_enospc_producer_transaction,"vsmmu-contract-producer-enospc",
	"Virtual SMMU ENOSPC producer transaction",producer_enospc_transaction_selftest,SELFTEST_EXPLICIT);

enum stop_fault{STOP_OK,STOP_SYNC_TIMEOUT,STOP_REJECT_SMR1,STOP_REJECT_S2CR1,STOP_GLOBAL_FAULT};

static int contract_run(struct results*r,enum stop_fault fault){
	iommu_fwspec gpu_specs[2],gmu_spec;
	struct vsmmu*f=fixture();
	iommu_domain *gpu=NULL,*gmu=NULL;
	unsigned gpu_cb,gmu_cb;
	int error,stop_error;
	bool gpu_attached=false,gmu_attached=false;

	if(!f)return ENOMEM;
	incoming_stale(f);
	if((error=fixture_specs(f,&f->gpu,gpu_specs,ARRAY_SIZE(gpu_specs)))!=0||
	   (error=fixture_specs(f,&f->gmu,&gmu_spec,1U))!=0)goto out;
	error=smmu_test_probe_config(&f->hw);
	if(fault==STOP_OK){
		check(r,f->hw.configured&&f->hw.streams&&
			!f->hw.streams[0].valid&&!f->hw.streams[1].valid&&
			!f->hw.streams[2].valid&&
			REG(f,SMMU_GR0_SMR(0))==0&&REG(f,SMMU_GR0_SMR(1))==0&&
			REG(f,SMMU_GR0_SMR(2))==0&&
			REG(f,SMMU_GR0_SMR(0))!=incoming_smr[0]&&
			REG(f,SMMU_GR0_SMR(1))!=incoming_smr[1]&&
			REG(f,SMMU_GR0_SMR(2))!=incoming_smr[2]&&
			(REG(f,SMMU_GR0_S2CR(0))&SMMU_S2CR_TYPE_MASK)==SMMU_S2CR_TYPE_BYPASS&&
			(REG(f,SMMU_GR0_S2CR(1))&SMMU_S2CR_TYPE_MASK)==SMMU_S2CR_TYPE_BYPASS&&
			(REG(f,SMMU_GR0_S2CR(2))&SMMU_S2CR_TYPE_MASK)==SMMU_S2CR_TYPE_BYPASS&&
			REG(f,SMMU_GR0_S2CR(0))!=incoming_s2cr[0]&&
			REG(f,SMMU_GR0_S2CR(1))!=incoming_s2cr[1]&&
			REG(f,SMMU_GR0_S2CR(2))!=incoming_s2cr[2]&&
			(REG(f,SMMU_GR0_SCR0)&
			 (SMMU_SCR0_GFRE|SMMU_SCR0_PTM|SMMU_SCR0_VMIDPNE))==
			 (SMMU_SCR0_GFRE|SMMU_SCR0_PTM|SMMU_SCR0_VMIDPNE)&&
			!(REG(f,SMMU_GR0_SCR0)&
				 (SMMU_SCR0_GFIE|SMMU_SCR0_GCFGFIE|SMMU_SCR0_CLIENTPD))&&
				(REG(f,SMMU_GR0_SCR0)&SMMU_SCR0_USFCFG),
		      "probe builds the stream table and SCR0 policy");
		check_unknown_slots(r,f,"probe does not touch unknown slots");
	}
	if(error)goto out;
	gmu=smmu_ops.domain_alloc(&f->hw.provider,&f->gmu,&gmu_spec,1U);
	gpu=smmu_ops.domain_alloc(&f->hw.provider,&f->gpu,gpu_specs,ARRAY_SIZE(gpu_specs));
	if(!gmu||!gpu){
		error=errno?errno:ENOMEM;
		goto out;
	}
	error=smmu_ops.attach_dev(gmu,&f->gmu,&gmu_spec,1U);
	if(error)goto out;
	gmu_attached=true;
	error=smmu_ops.attach_dev(gpu,&f->gpu,gpu_specs,ARRAY_SIZE(gpu_specs));
	if(error)goto out;
	gpu_attached=true;
	if((error=smmu_ops.context_bank(gpu,&gpu_cb))!=0||
	   (error=smmu_ops.context_bank(gmu,&gmu_cb))!=0)goto out;
	if(fault==STOP_OK){
		check_unknown_slots(r,f,"attach does not touch unknown slots");
		check(r,gpu_cb!=gmu_cb&&constructed_streams(f,gpu_cb,gmu_cb),
		      "attach records DT streams in the constructed consumer table");
		error=smmu_ops.map(gpu,PAGE,2U*PAGE,PAGE,IOMMU_READ|IOMMU_WRITE);
		if(error)goto out;
		if(smmu_ops.unmap(gpu,PAGE,PAGE)!=PAGE){
			error=EIO;
			goto out;
		}
		check_unknown_slots(r,f,"runtime mapping and unmapping do not touch unknown slots");
	}
	/* The producer phase has drained both DMA masters before the translator runs. */
	f->gmu.dma_stopped=f->gpu.dma_stopped=true;
	/* Keep GMU active so the contract exercises the constructed bypass form. */
	f->gmu.dma_handoff_retained=true;
	f->handoff=true;
	f->sync_stuck=fault==STOP_SYNC_TIMEOUT;
	if(fault==STOP_SYNC_TIMEOUT){
		smmu_fault_init(&f->hw);
		f->hw.fault_stopping=true;
		f->gfsr_reads=0;
		f->gfsr_sequence=0;
		f->sync_count=0;
	}
	if(fault==STOP_REJECT_SMR1){
		f->deny_smr1=true;
		REG(f,SMMU_GR0_SMR(1))=SMMU_SMR_VALID|2U;
	}
	if(fault==STOP_REJECT_S2CR1){
		f->deny_s2cr1=true;
	}
	if(fault==STOP_REJECT_SMR1||fault==STOP_REJECT_S2CR1){
		smmu_fault_init(&f->hw);
		f->hw.fault_stopping=true;
		f->gfsr_reads=0;
		f->gfsr_sequence=0;
	}
	if(fault==STOP_GLOBAL_FAULT){
		smmu_fault_init(&f->hw);
		f->hw.fault_stopping=true;
		f->gfsr_reads=0;
		f->gfsr_sequence=0;
		REG(f,SMMU_GR0_GFSR)=1U;
	}
	f->sync=0;
	stop_error=smmu_test_handoff_stop(&f->hw);
	check_handoff_access(r,f,"handoff only accesses guest slots and permitted readbacks");
	if(fault==STOP_SYNC_TIMEOUT){
		check(r,f->sync&&stop_error==ETIMEDOUT&&f->sync_count==1&&
		      f->gfsr_reads==1&&f->gfsr_sequence>=f->sync,
		      "handoff propagates failed TLB sync after the forced GFRE sample");
	}else if(fault==STOP_GLOBAL_FAULT){
		check(r,!stop_error&&f->gfsr_reads==1&&f->gfsr_sequence>=f->sync&&
			!f->hw.configured&&!f->clientpd&&port_closed(f),
			"handoff reports a latched global fault without failing a successful stop");
	}else if(fault==STOP_REJECT_SMR1){
		bool rejected=f->handoff_rejected&&f->handoff_rejected_reg==SMMU_GR0_SMR(1)&&
			f->handoff_rejected_value==0&&!f->restore_smr_attempted&&
			stop_error==EIO&&!f->hw.configured&&!f->clientpd&&port_closed(f)&&
			f->deny_smr1&&f->gfsr_reads==1;
		if(!rejected)log_error("SMR1 reject: attempted %u/%#x/%#x clientpd %u stop %d",
			f->handoff_rejected,f->handoff_rejected_reg,f->handoff_rejected_value,
			f->clientpd,stop_error);
		check(r,rejected,"rejected SMR1 route fails the handoff closed");
	}else if(fault==STOP_REJECT_S2CR1){
		bool rejected=f->handoff_rejected&&f->handoff_rejected_reg==SMMU_GR0_S2CR(1)&&
			f->handoff_rejected_value==HANDOFF_FAULT_S2CR(f)&&
			!f->restore_s2cr_attempted&&stop_error==EIO&&!f->hw.configured&&
			!f->clientpd&&port_closed(f)&&f->deny_s2cr1&&f->gfsr_reads==1;
		if(!rejected)log_error("S2CR1 reject: attempted %u/%#x/%#x S2CR %#x clientpd %u stop %d",
			f->handoff_rejected,f->handoff_rejected_reg,f->handoff_rejected_value,
			REG(f,SMMU_GR0_S2CR(1)),f->clientpd,stop_error);
		check(r,rejected,"rejected S2CR1 route fails the handoff closed");
	}else{
		check(r,!stop_error&&constructed_handoff(f),
		      "handoff installs constructed routes from the active stream table");
		check(r,!f->restore_smr_attempted&&!f->restore_s2cr_attempted&&
			!f->wrote_handoff_ttbr&&!f->wrote_incoming_scr0,
		      "handoff does not replay firmware routes, TTBRs or SCR0");
		check(r,!f->clientpd&&port_closed(f)&&
			(REG(f,SMMU_GR0_SCR0)&SMMU_SCR0_EXIDENABLE)&&
			stream_route(f,0x7fU)==SMMU_S2CR_TYPE_FAULT,
			"handoff never lets a client bypass and keeps unmatched streams faulting");
		check(r,handoff_context_writes(f,gpu_cb,gmu_cb),
		      "handoff resets only owned contexts and programs inherited contexts");
		check(r,!(REG(f,CB(gpu_cb)+SMMU_CB_SCTLR)&SMMU_SCTLR_M)&&
			!(REG(f,CB(gmu_cb)+SMMU_CB_SCTLR)&SMMU_SCTLR_M)&&
			(REG(f,PAGE+SMMU_GR1_CBAR(gpu_cb))&SMMU_CBAR_TYPE_MASK)==
			 SMMU_CBAR_TYPE_S1_TRANS_S2_BYPASS&&
			(REG(f,PAGE+SMMU_GR1_CBAR(gmu_cb))&SMMU_CBAR_TYPE_MASK)==
			 SMMU_CBAR_TYPE_S1_TRANS_S2_BYPASS&&
			f->route_write<f->invalidate&&f->invalidate<f->sync,
		      "handoff retires OS contexts and invalidates before syncing");
	}
out:
	f->sync_stuck=false;
	f->hw.fault_stopping=false;
	f->reject_restore_reg=0;
	if(gpu_attached)(void)smmu_ops.detach_dev(gpu,&f->gpu);
	if(gmu_attached)(void)smmu_ops.detach_dev(gmu,&f->gmu);
	if(gpu)smmu_ops.domain_free(gpu);
	if(gmu)smmu_ops.domain_free(gmu);
	check_handoff_access(r,f,"teardown only accesses guest slots and permitted readbacks");
	/* A detach can queue the report of a latched global fault. */
	if(f->hw.fault_queue)smmu_fault_stop(&f->hw);
	free(f->hw.streams);
	free(f);
	return error;
}

static int refused_probe_selftest(struct results*r){
	struct vsmmu*f=fixture();

	if(!f)return ENOMEM;
	/* Without incoming routes the probe ends by turning the extended IDs on. */
	for(unsigned i=0;i<SLOTS;i++)REG(f,SMMU_GR0_SMR(i))=0;
	f->deny_scr0_exid=true;
	check(r,smmu_test_probe_config(&f->hw)==EIO&&!f->hw.configured,
	      "probe refuses an SMMU that drops a stream ID setting");
	check(r,port_closed(f),"refused probe leaves unmatched streams faulting");
	free(f->hw.streams);
	free(f);

	if(!(f=fixture()))return ENOMEM;
	/* Qualcomm firmware drops CLIENTPD, the SM8750 hung in boot over it. */
	f->clientpd_zero=true;
	REG(f,SMMU_GR0_SCR0)=0;
	check(r,!smmu_test_probe_config(&f->hw)&&f->hw.configured&&port_closed(f),
	      "probe accepts an SMMU whose client port cannot be disabled");
	free(f->hw.streams);
	free(f);
	return 0;
}

static int contract_selftest(void){
	struct results r={0};
	int error=contract_run(&r,STOP_OK);

	if(!error)error=contract_run(&r,STOP_SYNC_TIMEOUT);
	if(!error)error=contract_run(&r,STOP_REJECT_SMR1);
	if(!error)error=contract_run(&r,STOP_REJECT_S2CR1);
	if(!error)error=contract_run(&r,STOP_GLOBAL_FAULT);
	if(!error)error=qcom_bypass_probe_selftest(&r);
	if(!error)error=skip_init_shared_context_selftest(&r);
	if(!error)error=stream_cleanup_failure_selftest(&r);
	if(!error)error=skip_init_reuse_selftest(&r);
	if(!error)error=previous_gpu_banks_selftest(&r);
	if(!error)error=refused_probe_selftest(&r);
	if(error)log_error("Cannot exercise provider paths: %s",strerror(error));
	log_info("Virtual SMMU handoff contract: %u passed, %u failed",r.passed,r.failed);
	return error?error:(r.failed?EIO:0);
}

REGISTER_DRIVER_SELFTEST(vsmmu_model,"vsmmu-model","Virtual SMMU register model",
	model_selftest,SELFTEST_EXPLICIT);
REGISTER_DRIVER_SELFTEST(vsmmu_contract,"vsmmu-contract","Virtual SMMU handoff contract",
	contract_selftest,SELFTEST_EXPLICIT);
