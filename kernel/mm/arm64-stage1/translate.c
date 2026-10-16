/* SPDX-License-Identifier: LGPL-3.0-or-later */

/* VMSAv8-64 walk and permission rules follow Arm DDI0487M.c and the isolated
 * translation core in efi-wrapper/loader/mmu_aarch64.c. */
#include"stage1-private.h"

static int read_table(
	const arm64_stage1_physical_ops*ops,void*physical,uint64_t address,void*data,size_t size
){
	if(ops->read_authorized)return ops->read_authorized(physical,address,data,size);
	if(ops->authorize(physical,address,size,ARM64_STAGE1_READ))return EFAULT;
	return ops->read(physical,address,data,size);
}

static int physical_access(
	const arm64_stage1_physical_ops*ops,void*physical,uint64_t address,size_t size,
	arm64_stage1_access access,arm64_stage1_translation*translation
){
	if(address>ARM64_STAGE1_PA_MASK||size-1>ARM64_STAGE1_PA_MASK-address)
		return stage1_fault(translation,ARM64_STAGE1_ADDRESS_SIZE,translation->level,false);
	if(ops->authorize(physical,address,size,access))
		return stage1_fault(translation,ARM64_STAGE1_PERMISSION,translation->level,false);
	return 0;
}

static int leaf_permissions(
	const arm64_stage1_state*state,const arm64_stage1_context*context,uint64_t descriptor,
	uint64_t restrictions,arm64_stage1_access access,arm64_stage1_translation*translation
){
	bool el2=state->regime==ARM64_STAGE1_REGIME_EL2;
	bool el0=!!(descriptor&(UINT64_C(1)<<6))&&!(restrictions&STAGE1_TABLE_NO_EL0);
	bool read_only=!!((descriptor&(UINT64_C(1)<<7))||(restrictions&STAGE1_TABLE_RO));
	bool use_el0=!el2&&(context->level==ARM64_STAGE1_EL0||(!(access&ARM64_STAGE1_EXECUTE)&&context->unprivileged&&!context->uao));
	bool readable=!use_el0||el0;
	bool pan=!context->address_translate&&context->level==ARM64_STAGE1_EL1&&context->pan&&!use_el0&&el0;
	bool pxn=!!((descriptor&STAGE1_DESC_PXN)||(restrictions&STAGE1_TABLE_PXN));
	bool uxn=!!((descriptor&STAGE1_DESC_UXN)||(restrictions&STAGE1_TABLE_UXN));
	/* DDI0487M.c: ordinary EL2 uses XN[54]/XNTable[60], with neither
	 * privileged/user execute separation nor the EL1 writable-user rule. */
	bool no_execute=el2||context->level==ARM64_STAGE1_EL0?uxn:(pxn||(el0&&!read_only));
	if((state->registers[ARM64_STAGE1_SCTLR]&ARM64_STAGE1_SCTLR_WXN)&&!read_only)no_execute=true;
	translation->permissions=0;
	if(readable&&!pan)translation->permissions|=ARM64_STAGE1_READ;
	if(readable&&!pan&&!read_only)translation->permissions|=ARM64_STAGE1_WRITE;
	if(!no_execute&&(context->level!=ARM64_STAGE1_EL0||el0))translation->permissions|=ARM64_STAGE1_EXECUTE;
	if((translation->permissions&access)!=access)
		return stage1_fault(translation,ARM64_STAGE1_PERMISSION,translation->level,false);
	return 0;
}

int arm64_stage1_translate(
	const arm64_stage1_state*state,const arm64_stage1_physical_ops*ops,void*physical,
	uint64_t address,size_t size,arm64_stage1_access access,const arm64_stage1_context*context,
	arm64_stage1_translation*translation
){
	if(!state||!ops||(!ops->read&&!ops->read_authorized)||!ops->authorize||!translation||!context||!size||
		!access||(access&~ARM64_STAGE1_ACCESS_MASK)||(unsigned)context->level>ARM64_STAGE1_EL2)return EINVAL;
	if((unsigned)state->regime>ARM64_STAGE1_REGIME_EL2)return EINVAL;
	if((state->regime==ARM64_STAGE1_REGIME_EL2)!=(context->level==ARM64_STAGE1_EL2))return EINVAL;
	memset(translation,0,sizeof(*translation));
	if(!(state->registers[ARM64_STAGE1_SCTLR]&ARM64_STAGE1_SCTLR_M)){
		translation->physical=address;
		translation->identity=true;
		translation->level=3;
		translation->page_size=UINT64_C(1)<<12;
		translation->span=(size_t)(translation->page_size-(address&(translation->page_size-1)));
		if(size<translation->span)translation->span=size;
		translation->permissions=ARM64_STAGE1_ACCESS_MASK;
		return physical_access(ops,physical,address,translation->span,access,translation);
	}
	stage1_geometry geometry={0};
	int error=stage1_geometry_prepare(state,address,access,&geometry,translation);
	if(error)return error;
	uint64_t table=geometry.table,restrictions=0;
	for(unsigned level=geometry.first_level;level<=3;level++){
		unsigned shift=geometry.page_shift+geometry.index_bits*(3-level);
		unsigned index_bits=level==geometry.first_level?geometry.root_bits:geometry.index_bits;
		uint64_t index=(geometry.address>>shift)&((UINT64_C(1)<<index_bits)-1);
		if(table>geometry.pa_mask||index*sizeof(uint64_t)>geometry.pa_mask-table)
			return stage1_fault(translation,ARM64_STAGE1_ADDRESS_SIZE,level,true);
		uint64_t location=table+index*sizeof(uint64_t),descriptor;
		if(read_table(ops,physical,location,&descriptor,sizeof(descriptor)))
			return stage1_fault(translation,ARM64_STAGE1_EXTERNAL_WALK,level,true);
		if(!(descriptor&STAGE1_DESC_VALID))return stage1_fault(translation,ARM64_STAGE1_TRANSLATION,level,false);
		uint64_t output=descriptor&STAGE1_DESC_PA_MASK;
		if(output&((UINT64_C(1)<<geometry.page_shift)-1))
			return stage1_fault(translation,ARM64_STAGE1_TRANSLATION,level,level<3);
		if(output&~geometry.pa_mask)return stage1_fault(translation,ARM64_STAGE1_ADDRESS_SIZE,level,level<3);
		if(level<3&&(descriptor&STAGE1_DESC_TABLE)){
			table=output;
			if(!geometry.hierarchical_disabled)restrictions|=descriptor;
			else restrictions|=descriptor&STAGE1_TABLE_NS;
			continue;
		}
		bool block=level<3&&!(descriptor&STAGE1_DESC_TABLE)&&level>0&&(geometry.page_shift==12||level==2);
		if(!block&&!(level==3&&(descriptor&STAGE1_DESC_TABLE)))
			return stage1_fault(translation,ARM64_STAGE1_TRANSLATION,level,false);
		uint64_t page_size=UINT64_C(1)<<shift;
		if(output&(page_size-1))return stage1_fault(translation,ARM64_STAGE1_TRANSLATION,level,false);
		if(!(descriptor&STAGE1_DESC_AF))return stage1_fault(translation,ARM64_STAGE1_ACCESS_FLAG,level,false);
		translation->physical=output|(geometry.address&(page_size-1));
		translation->page_size=page_size;
		translation->span=(size_t)(page_size-(geometry.address&(page_size-1)));
		if(size<translation->span)translation->span=size;
		translation->descriptor=descriptor;
		translation->descriptor_address=location;
		translation->level=(uint8_t)level;
		translation->mair=(uint8_t)(state->registers[ARM64_STAGE1_MAIR]>>(((descriptor>>2)&7U)*8));
		translation->shareability=(uint8_t)((descriptor>>8)&3U);
		translation->non_secure=!!((descriptor&(UINT64_C(1)<<5))||(restrictions&STAGE1_TABLE_NS));
		if((error=leaf_permissions(state,context,descriptor,restrictions,access,translation)))return error;
		return physical_access(ops,physical,translation->physical,translation->span,access,translation);
	}
	return EFAULT;
}

int arm64_stage1_address_translate(
	arm64_stage1_state*state,const arm64_stage1_physical_ops*ops,void*physical,
	uint64_t address,arm64_stage1_access access,arm64_stage1_level level
){
	if(!state||!ops||(access!=ARM64_STAGE1_READ&&access!=ARM64_STAGE1_WRITE))return EINVAL;
	const arm64_stage1_context context={.level=level,.address_translate=true};
	arm64_stage1_translation translation={0};
	int error=arm64_stage1_translate(state,ops,physical,address,1,access,&context,&translation);
	if(error==EINVAL||error==ENOTSUP)return error;
	uint64_t value=STAGE1_PAR_RES1;
	if(error){
		value|=UINT64_C(1)|((uint64_t)translation.fault_status<<1);
		if(translation.table_walk_fault)value|=UINT64_C(1)<<8;
	}else{
		value|=translation.physical&STAGE1_DESC_PA_MASK;
		value|=(uint64_t)translation.mair<<56;
		value|=(uint64_t)translation.shareability<<7;
		if(translation.non_secure)value|=UINT64_C(1)<<9;
	}
	state->registers[ARM64_STAGE1_PAR]=value;
	return 0;
}
