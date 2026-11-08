/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "arm64-stage1-test"
#include<kernel/mm/arm64-stage1.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define TEST_PHYSICAL_BASE UINT64_C(0x100000)
#define TEST_DESC_VALID UINT64_C(1)
#define TEST_DESC_PAGE UINT64_C(2)
#define TEST_DESC_AF (UINT64_C(1)<<10)
#define TEST_DESC_RO (UINT64_C(1)<<7)
#define TEST_DESC_USER (UINT64_C(1)<<6)
#define TEST_TABLE_RO (UINT64_C(1)<<62)
#define TEST_TABLE_NO_USER (UINT64_C(1)<<61)
#define TEST_TABLE_PXN (UINT64_C(1)<<59)
#define TEST_TABLE_XN (UINT64_C(1)<<60)
#define TEST_DESC_PXN (UINT64_C(1)<<53)
#define TEST_DESC_XN (UINT64_C(1)<<54)

typedef struct translation_fixture{
	uint8_t*memory;
	size_t size;
	unsigned page_shift;
	unsigned reads;
	unsigned authorizations;
	int read_error;
	uint64_t denied;
	uint64_t virtual;
	uint64_t data;
	uint64_t*leaf;
	uint64_t*parent;
	arm64_stage1_state state;
}translation_fixture;

static unsigned passed,failed;
#if defined(__aarch64__)
extern int arm64_memory_selftest(void);
#endif

static void check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
}

static int authorize(void*context,uint64_t address,size_t size,arm64_stage1_access access){
	translation_fixture*f=context;
	(void)access;
	f->authorizations++;
	if(address<TEST_PHYSICAL_BASE||address-TEST_PHYSICAL_BASE>=f->size||size>f->size-(address-TEST_PHYSICAL_BASE))return EFAULT;
	if(f->denied&&address>=f->denied&&address-f->denied<(UINT64_C(1)<<f->page_shift))return EACCES;
	return 0;
}

static int read_physical(void*context,uint64_t address,void*data,size_t size){
	translation_fixture*f=context;
	f->reads++;
	if(authorize(context,address,size,ARM64_STAGE1_READ))return EFAULT;
	if(f->read_error)return f->read_error;
	memcpy(data,f->memory+address-TEST_PHYSICAL_BASE,size);
	return 0;
}

static const arm64_stage1_physical_ops physical_ops={.read=read_physical,.authorize=authorize};

static bool fixture(translation_fixture*f,unsigned shift,uint64_t virtual){
	memset(f,0,sizeof(*f));
	f->page_shift=shift;
	f->size=(size_t)5<<shift;
	f->memory=malloc(f->size);
	if(!f->memory)return false;
	memset(f->memory,0,f->size);
	f->virtual=virtual;
	unsigned bits=shift==12?9:shift==14?11:13;
	unsigned width=shift==14?47:48;
	unsigned levels=(width-shift+bits-1)/bits,first=4-levels;
	uint64_t root=TEST_PHYSICAL_BASE;
	unsigned table_page=0;
	for(unsigned level=first;level<=3;level++){
		uint64_t*table=(void*)(f->memory+((size_t)table_page<<shift));
		unsigned index=(unsigned)((virtual>>(shift+bits*(3-level)))&((1U<<bits)-1));
		if(level==first)index&=(1U<<(width-shift-bits*(levels-1)))-1;
		if(level==3){
			f->data=TEST_PHYSICAL_BASE+((uint64_t)(table_page+1)<<shift);
			f->leaf=table+index;
			*f->leaf=f->data|TEST_DESC_VALID|TEST_DESC_PAGE|TEST_DESC_AF|(UINT64_C(3)<<8);
		}else{
			f->parent=table+index;
			*f->parent=(TEST_PHYSICAL_BASE+((uint64_t)(table_page+1)<<shift))|TEST_DESC_VALID|TEST_DESC_PAGE;
		}
		table_page++;
	}
	arm64_stage1_init(&f->state);
	f->state.registers[ARM64_STAGE1_TTBR0]=root;
	f->state.registers[ARM64_STAGE1_TTBR1]=root;
	uint64_t granule=shift==12?0:shift==14?2:1;
	f->state.registers[ARM64_STAGE1_TCR]=(64U-width)|((uint64_t)(64U-width)<<16)|(UINT64_C(5)<<32)|(granule<<14)|
		((uint64_t)(shift==12?2:shift==14?1:3)<<30);
	f->state.registers[ARM64_STAGE1_MAIR]=UINT64_C(0xff);
	f->state.registers[ARM64_STAGE1_SCTLR]=ARM64_STAGE1_SCTLR_M;
	return true;
}

static int translate(
	translation_fixture*f,uint64_t address,arm64_stage1_access access,
	arm64_stage1_context context,arm64_stage1_translation*result
){
	return arm64_stage1_translate(&f->state,&physical_ops,f,address,16,access,&context,result);
}

static void granule_tests(void){
	const unsigned shifts[]={12,14,16};
	for(unsigned i=0;i<ARRAY_SIZE(shifts);i++){
		translation_fixture f;
		if(!fixture(&f,shifts[i],UINT64_C(0x12340000))){
			check(false,"allocate granule fixture");
			continue;
		}
		arm64_stage1_translation result;
		check(!translate(&f,f.virtual+7,ARM64_STAGE1_READ,(arm64_stage1_context){.level=ARM64_STAGE1_EL1},&result),"walk a configured granule");
		check(result.physical==f.data+7&&result.page_size==(UINT64_C(1)<<shifts[i])&&result.span==16,"preserve granule offsets and leaf span");
		check(!arm64_stage1_address_translate(&f.state,&physical_ops,&f,f.virtual+7,ARM64_STAGE1_READ,ARM64_STAGE1_EL1),"perform AT on a valid leaf");
		uint64_t par=f.state.registers[ARM64_STAGE1_PAR];
		check(!(par&1)&&(par&UINT64_C(0x0000fffffffff000))==f.data&&(par>>56)==0xff,"PAR contains translated PA and MAIR attribute");
		*f.leaf&=~TEST_DESC_AF;
		check(translate(&f,f.virtual,ARM64_STAGE1_READ,(arm64_stage1_context){.level=ARM64_STAGE1_EL1},&result)==EFAULT&&
			result.fault_status==ARM64_STAGE1_ACCESS_FLAG+3,"reject leaves without Access Flag");
		free(f.memory);
	}
}

static void permission_tests(void){
	translation_fixture f;
	if(!fixture(&f,12,UINT64_C(0x12345000))){
		check(false,"allocate permission fixture");
		return;
	}
	arm64_stage1_context privileged={.level=ARM64_STAGE1_EL1},user={.level=ARM64_STAGE1_EL0};
	arm64_stage1_translation result;
	check(!translate(&f,f.virtual,ARM64_STAGE1_WRITE,privileged,&result),"privileged RW leaf permits writes");
	check(translate(&f,f.virtual,ARM64_STAGE1_READ,user,&result)==EFAULT,"EL0 cannot read a privileged leaf");
	check(translate(&f,f.virtual,ARM64_STAGE1_EXECUTE,user,&result)==EFAULT,"EL0 cannot execute a privileged leaf with UXN clear");
	*f.leaf|=TEST_DESC_RO|TEST_DESC_USER;
	check(!translate(&f,f.virtual,ARM64_STAGE1_READ,user,&result),"user RO leaf permits EL0 reads");
	check(translate(&f,f.virtual,ARM64_STAGE1_WRITE,privileged,&result)==EFAULT,"read-only leaf also rejects privileged writes");
	*f.parent|=TEST_TABLE_NO_USER;
	check(translate(&f,f.virtual,ARM64_STAGE1_READ,user,&result)==EFAULT,"table AP restrictions apply to descendants");
	*f.parent&=~TEST_TABLE_NO_USER;
	*f.leaf&=~TEST_DESC_RO;
	*f.parent|=TEST_TABLE_RO;
	check(translate(&f,f.virtual,ARM64_STAGE1_WRITE,privileged,&result)==EFAULT,"hierarchical read-only restriction overrides writable leaf");
	f.state.registers[ARM64_STAGE1_TCR]|=ARM64_STAGE1_TCR_HPD0;
	check(!translate(&f,f.virtual,ARM64_STAGE1_WRITE,privileged,&result),"HPD disables hierarchical AP restrictions");
	f.state.registers[ARM64_STAGE1_TCR]&=~ARM64_STAGE1_TCR_HPD0;
	*f.parent&=~TEST_TABLE_RO;
	*f.leaf&=~TEST_DESC_USER;
	*f.parent|=TEST_TABLE_PXN;
	check(translate(&f,f.virtual,ARM64_STAGE1_EXECUTE,privileged,&result)==EFAULT,"table PXN blocks privileged execution");
	*f.parent&=~TEST_TABLE_PXN;
	f.state.registers[ARM64_STAGE1_SCTLR]|=ARM64_STAGE1_SCTLR_WXN;
	check(translate(&f,f.virtual,ARM64_STAGE1_EXECUTE,privileged,&result)==EFAULT,"WXN blocks writable code");
	f.state.registers[ARM64_STAGE1_SCTLR]&=~ARM64_STAGE1_SCTLR_WXN;
	privileged.unprivileged=true;
	check(translate(&f,f.virtual,ARM64_STAGE1_READ,privileged,&result)==EFAULT,"unprivileged access uses EL0 permission");
	privileged.uao=true;
	check(!translate(&f,f.virtual,ARM64_STAGE1_READ,privileged,&result),"UAO selects privileged permission for unprivileged access");
	privileged.unprivileged=false,privileged.uao=false,privileged.pan=true;
	*f.leaf|=TEST_DESC_USER|TEST_DESC_RO;
	check(translate(&f,f.virtual,ARM64_STAGE1_READ,privileged,&result)==EFAULT,"PAN blocks privileged data access to user leaf");
	privileged.address_translate=true;
	check(!translate(&f,f.virtual,ARM64_STAGE1_READ,privileged,&result),"AT ignores PAN as required by architectural translation");
	free(f.memory);
}

static void ownership_tests(void){
	translation_fixture f;
	if(!fixture(&f,12,UINT64_C(0x12345000))){
		check(false,"allocate ownership fixture");
		return;
	}
	arm64_stage1_context context={.level=ARM64_STAGE1_EL1};
	arm64_stage1_translation result;
	f.denied=TEST_PHYSICAL_BASE;
	check(translate(&f,f.virtual,ARM64_STAGE1_READ,context,&result)==EFAULT&&result.table_walk_fault&&!f.reads,
		"reject unowned table before reading its bytes");
	f.denied=f.data;
	check(translate(&f,f.virtual,ARM64_STAGE1_READ,context,&result)==EFAULT&&result.fault_status==ARM64_STAGE1_PERMISSION+3,
		"guest descriptors cannot authorize unowned physical backing");
	f.state.registers[ARM64_STAGE1_SCTLR]=0;
	check(translate(&f,f.data,ARM64_STAGE1_READ,context,&result)==EFAULT,"MMU-off identity accesses retain ownership enforcement");
	f.denied=0;
	check(!translate(&f,f.data+5,ARM64_STAGE1_READ,context,&result)&&result.identity&&result.physical==f.data+5,
		"MMU-off authorized accesses use actual physical identity");
	f.state.registers[ARM64_STAGE1_SCTLR]=ARM64_STAGE1_SCTLR_M;
	uint64_t tagged=f.virtual|UINT64_C(0xab00000000000000);
	check(translate(&f,tagged,ARM64_STAGE1_READ,context,&result)==EFAULT,"reject tagged addresses without TBI");
	f.state.registers[ARM64_STAGE1_TCR]|=ARM64_STAGE1_TCR_TBI0;
	check(!translate(&f,tagged,ARM64_STAGE1_READ,context,&result)&&result.physical==f.data,"TBI strips data address tag");
	f.state.registers[ARM64_STAGE1_TCR]|=ARM64_STAGE1_TCR_TBID0;
	check(translate(&f,tagged,ARM64_STAGE1_EXECUTE,context,&result)==EFAULT,"TBID preserves instruction tag rejection");
	uint64_t original=f.state.registers[ARM64_STAGE1_TCR],generation=f.state.generation;
	check(arm64_stage1_register_write(&f.state,ARM64_STAGE1_TCR,original|ARM64_STAGE1_TCR_DS)==ENOTSUP&&
		f.state.registers[ARM64_STAGE1_TCR]==original&&f.state.generation==generation,"reject unimplemented LPA2 without partial register change");
	check(arm64_stage1_register_write(&f.state,ARM64_STAGE1_TCR,original|ARM64_STAGE1_TCR_HA)==ENOTSUP,"reject unimplemented hardware AF mutation");
	*f.leaf=0;
	check(!arm64_stage1_address_translate(&f.state,&physical_ops,&f,f.virtual,ARM64_STAGE1_READ,ARM64_STAGE1_EL1)&&
		(f.state.registers[ARM64_STAGE1_PAR]&1),"AT records translation failure in PAR without failing the instruction");
	free(f.memory);
}

static void authorized_read_tests(void){
	const unsigned shifts[]={12,14,16};
	for(unsigned i=0;i<ARRAY_SIZE(shifts);i++){
		translation_fixture f;
		if(!fixture(&f,shifts[i],UINT64_C(0x12345000))){
			check(false,"allocate fused table-read fixture");
			continue;
		}
		arm64_stage1_context context={.level=ARM64_STAGE1_EL1};
		arm64_stage1_translation normal={0},fused={0};
		int error=translate(&f,f.virtual+7,ARM64_STAGE1_READ,context,&normal);
		unsigned normal_reads=f.reads,normal_authorizations=f.authorizations;
		arm64_stage1_physical_ops operations=physical_ops;
		operations.read_authorized=read_physical;
		operations.read=NULL;
		f.reads=f.authorizations=0;
		int combined=arm64_stage1_translate(&f.state,&operations,&f,f.virtual+7,16,ARM64_STAGE1_READ,&context,&fused);
		check(
			!error&&!combined&&!memcmp(&normal,&fused,sizeof(fused))&&f.reads==normal_reads&&
			f.authorizations+f.reads==normal_authorizations,
			"fused table reads keep every translation result and remove only duplicate descriptor authorization"
		);
		f.read_error=EIO;
		check(
			arm64_stage1_translate(&f.state,&operations,&f,f.virtual,16,ARM64_STAGE1_READ,&context,&fused)==EFAULT&&
			fused.table_walk_fault&&fused.fault_status==ARM64_STAGE1_EXTERNAL_WALK+fused.level,
			"a fused copy failure reports an external walk fault even when physical permission is granted"
		);
		f.read_error=0;
		f.denied=TEST_PHYSICAL_BASE;
		f.reads=f.authorizations=0;
		check(
			arm64_stage1_translate(&f.state,&operations,&f,f.virtual,16,ARM64_STAGE1_READ,&context,&fused)==EFAULT&&
			fused.table_walk_fault&&fused.fault_status==ARM64_STAGE1_EXTERNAL_WALK+fused.level&&f.reads==1,
			"the fused callback rejects a denied descriptor before consuming its bytes with the same walk-fault syndrome"
		);
		f.denied=f.data;
		check(
			arm64_stage1_translate(&f.state,&operations,&f,f.virtual,16,ARM64_STAGE1_WRITE,&context,&fused)==EFAULT&&
			!fused.table_walk_fault&&fused.fault_status==ARM64_STAGE1_PERMISSION+3,
			"fused descriptor reads do not authorize an inaccessible final writable operand"
		);
		f.state.registers[ARM64_STAGE1_SCTLR]=0;
		f.reads=0;
		check(
			arm64_stage1_translate(&f.state,&operations,&f,f.data,16,ARM64_STAGE1_READ,&context,&fused)==EFAULT&&
			!f.reads&&!fused.table_walk_fault,"MMU-off accesses still enforce final ownership without any table callback"
		);
		free(f.memory);
	}
}

static void upper_and_block_tests(void){
	translation_fixture f;
	arm64_stage1_context context={.level=ARM64_STAGE1_EL1};
	arm64_stage1_translation result;
	uint64_t upper=UINT64_C(0xffff000012345000);
	if(fixture(&f,12,upper)){
		check(!translate(&f,upper,ARM64_STAGE1_READ,context,&result)&&result.physical==f.data,"select TTBR1 for a canonical upper address");
		f.state.registers[ARM64_STAGE1_TCR]|=ARM64_STAGE1_TCR_EPD1;
		check(translate(&f,upper,ARM64_STAGE1_READ,context,&result)==EFAULT,"EPD1 prevents upper table walks");
		f.state.registers[ARM64_STAGE1_TCR]&=~ARM64_STAGE1_TCR_EPD1;
		f.state.registers[ARM64_STAGE1_TCR]|=ARM64_STAGE1_TCR_TBI1;
		check(!translate(&f,UINT64_C(0xabff000012345000),ARM64_STAGE1_READ,context,&result),"TBI1 normalizes upper address tags");
		free(f.memory);
	}else check(false,"allocate upper region fixture");
	const unsigned shifts[]={12,14,16};
	const uint64_t blocks[]={UINT64_C(0x200000),UINT64_C(0x2000000),UINT64_C(0x20000000)};
	for(unsigned i=0;i<ARRAY_SIZE(shifts);i++){
		uint64_t virtual=TEST_PHYSICAL_BASE+64;
		if(!fixture(&f,shifts[i],virtual)){
			check(false,"allocate block fixture");
			continue;
		}
		unsigned table_page=shifts[i]==12?2:1;
		uint64_t*table=(void*)(f.memory+((size_t)table_page<<shifts[i]));
		table[0]=TEST_DESC_VALID|TEST_DESC_AF;
		check(!translate(&f,virtual,ARM64_STAGE1_READ,context,&result)&&result.physical==virtual&&result.page_size==blocks[i],
			"translate level2 blocks with each supported granule");
		if(shifts[i]==12){
			table=(void*)(f.memory+4096);
			table[0]=TEST_DESC_VALID|TEST_DESC_AF;
			check(!translate(&f,virtual,ARM64_STAGE1_READ,context,&result)&&result.page_size==UINT64_C(0x40000000),"translate a4K level1 block");
		}else{
			table=(void*)f.memory;
			table[0]=TEST_DESC_VALID|TEST_DESC_AF;
			check(translate(&f,virtual,ARM64_STAGE1_READ,context,&result)==EFAULT,"reject level1 blocks requiring unimplemented LPA or LPA2");
		}
		free(f.memory);
	}
}

static void el2_tests(void){
	const unsigned shifts[]={12,14,16};
	const arm64_stage1_context context={.level=ARM64_STAGE1_EL2};
	for(unsigned i=0;i<ARRAY_SIZE(shifts);i++){
		translation_fixture f;
		if(!fixture(&f,shifts[i],UINT64_C(0x12340000))){
			check(false,"allocate ordinary EL2 translation fixture");
			continue;
		}
		f.state.regime=ARM64_STAGE1_REGIME_EL2;
		uint64_t granule=shifts[i]==12?0:shifts[i]==14?2:1;
		uint64_t tcr=ARM64_STAGE1_TCR_EL2_RES1|(shifts[i]==14?17U:16U)|(granule<<14)|
			(UINT64_C(5)<<ARM64_STAGE1_TCR_EL2_PS_SHIFT);
		check(!arm64_stage1_register_write(&f.state,ARM64_STAGE1_TCR,tcr),"accept EL2 TCR without interpreting PS/RES1 as T1SZ/EPD1");
		arm64_stage1_translation result;
		check(!arm64_stage1_register_write(
			&f.state,ARM64_STAGE1_TCR,tcr|ARM64_STAGE1_TCR_EPD0
		),"accept EL2 TCR.EPD0");
		check(
			translate(&f,f.virtual,ARM64_STAGE1_READ,context,&result)==EFAULT&&
			result.fault_status==ARM64_STAGE1_TRANSLATION&&!result.table_walk_fault,
			"EL2 EPD0 faults instead of walking TTBR0"
		);
		check(!arm64_stage1_register_write(&f.state,ARM64_STAGE1_TCR,tcr),
			"restore enabled EL2 translation configuration");
		check(
			!translate(&f,f.virtual+7,ARM64_STAGE1_READ,context,&result)&&result.physical==f.data+7,
			"ordinary EL2 walks each supported granule using its single TTBR0"
		);
		check(
			translate(&f,f.virtual|UINT64_C(0xffff000000000000),ARM64_STAGE1_READ,context,&result)==EFAULT,
			"ordinary EL2 never falls through to an EL1-style upper TTBR1 range"
		);
		uint64_t value=0;
		check(
			arm64_stage1_register_read(&f.state,ARM64_STAGE1_TTBR1,&value)==EINVAL&&
			arm64_stage1_register_write(&f.state,ARM64_STAGE1_TTBR1,f.data)==EINVAL,"ordinary EL2 has no TTBR1 register bank"
		);
		check(
			translate(&f,f.virtual,ARM64_STAGE1_READ,(arm64_stage1_context){.level=ARM64_STAGE1_EL1},&result)==EINVAL,
			"reject an EL1 access context applied to an ordinary EL2 translation bank"
		);
		*f.leaf|=TEST_DESC_USER|TEST_DESC_PXN;
		*f.parent|=TEST_TABLE_NO_USER|TEST_TABLE_PXN;
		check(!translate(&f,f.virtual,ARM64_STAGE1_EXECUTE,context,&result),"EL2 ignores EL1-only user and privileged-XN descriptor fields");
		*f.leaf|=TEST_DESC_XN;
		check(
			translate(&f,f.virtual,ARM64_STAGE1_EXECUTE,context,&result)==EFAULT&&result.fault_status==ARM64_STAGE1_PERMISSION+3,
			"EL2 leaf XN uses descriptor bit54 instead of PXN bit53"
		);
		*f.leaf&=~TEST_DESC_XN;
		*f.parent|=TEST_TABLE_XN;
		check(translate(&f,f.virtual,ARM64_STAGE1_EXECUTE,context,&result)==EFAULT,"EL2 hierarchical XN blocks execution");
		f.state.registers[ARM64_STAGE1_TCR]|=ARM64_STAGE1_TCR_EL2_HPD;
		check(!translate(&f,f.virtual,ARM64_STAGE1_EXECUTE,context,&result),"EL2 HPD bit24 disables hierarchical XN");
		f.state.registers[ARM64_STAGE1_TCR]&=~ARM64_STAGE1_TCR_EL2_HPD;
		*f.parent&=~TEST_TABLE_XN;
		*f.parent|=TEST_TABLE_RO;
		check(translate(&f,f.virtual,ARM64_STAGE1_WRITE,context,&result)==EFAULT,"EL2 hierarchical read-only applies to data writes");
		*f.parent&=~TEST_TABLE_RO;
		*f.leaf|=TEST_DESC_RO;
		check(translate(&f,f.virtual,ARM64_STAGE1_WRITE,context,&result)==EFAULT,"EL2 leaf AP2 rejects writes");
		*f.leaf&=~TEST_DESC_RO;
		f.state.registers[ARM64_STAGE1_SCTLR]|=ARM64_STAGE1_SCTLR_WXN;
		check(translate(&f,f.virtual,ARM64_STAGE1_EXECUTE,context,&result)==EFAULT,"EL2 WXN rejects writable instruction pages");
		f.state.registers[ARM64_STAGE1_SCTLR]&=~ARM64_STAGE1_SCTLR_WXN;
		uint64_t tagged=f.virtual|UINT64_C(0xab00000000000000);
		check(translate(&f,tagged,ARM64_STAGE1_READ,context,&result)==EFAULT,"EL2 rejects tags before TBI is enabled");
		f.state.registers[ARM64_STAGE1_TCR]|=ARM64_STAGE1_TCR_EL2_TBI|ARM64_STAGE1_TCR_EL2_TBID;
		check(!translate(&f,tagged,ARM64_STAGE1_READ,context,&result),"EL2 TBI bit20 removes data tags");
		check(translate(&f,tagged,ARM64_STAGE1_EXECUTE,context,&result)==EFAULT,"EL2 TBID bit29 keeps instruction tags significant");
		f.state.registers[ARM64_STAGE1_TCR]&=~ARM64_STAGE1_TCR_EL2_TBID;
		check(!translate(&f,tagged,ARM64_STAGE1_EXECUTE,context,&result),"EL2 TBI also removes instruction tags without TBID");
		f.denied=f.data;
		check(translate(&f,f.virtual,ARM64_STAGE1_READ,context,&result)==EFAULT,"EL2 descriptors cannot grant unowned physical memory");
		f.denied=TEST_PHYSICAL_BASE;
		check(
			translate(&f,f.virtual,ARM64_STAGE1_READ,context,&result)==EFAULT&&result.table_walk_fault,
			"EL2 rejects unowned table backing before reading descriptors"
		);
		f.denied=0;
		*f.leaf&=~TEST_DESC_AF;
		check(
			!arm64_stage1_address_translate(&f.state,&physical_ops,&f,f.virtual,ARM64_STAGE1_READ,ARM64_STAGE1_EL2)&&
			(f.state.registers[ARM64_STAGE1_PAR]&1),"AT S1E2 records an access-flag fault in PAR"
		);
		uint64_t original=f.state.registers[ARM64_STAGE1_TCR],generation=f.state.generation;
		const uint64_t unsupported[]={ARM64_STAGE1_TCR_EL2_HA,ARM64_STAGE1_TCR_EL2_HD,ARM64_STAGE1_TCR_EL2_DS};
		for(unsigned j=0;j<ARRAY_SIZE(unsupported);j++)check(
			arm64_stage1_register_write(&f.state,ARM64_STAGE1_TCR,original|unsupported[j])==ENOTSUP&&
			f.state.registers[ARM64_STAGE1_TCR]==original&&f.state.generation==generation,
			"reject unimplemented EL2 hardware AF/dirty updates and LPA2 without partial changes"
		);
		f.state.registers[ARM64_STAGE1_SCTLR]=0;
		check(!translate(&f,f.data,ARM64_STAGE1_READ,context,&result)&&result.identity,"EL2 MMU-off uses authorized physical identity");
		f.denied=f.data;
		check(translate(&f,f.data,ARM64_STAGE1_READ,context,&result)==EFAULT,"EL2 MMU-off still enforces physical ownership");
		free(f.memory);
	}
}

static int selftest(void){
	passed=failed=0;
	granule_tests();
	permission_tests();
	ownership_tests();
	authorized_read_tests();
	upper_and_block_tests();
	el2_tests();
#if defined(__aarch64__)
	check(!arm64_memory_selftest(),"generic ARM64 data instruction execution regression");
#endif
	log_info("ARM64 stage1 self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm64_stage1,"arm64-stage1","isolated ARM64 translation and ownership",selftest,SELFTEST_DEFAULT);
