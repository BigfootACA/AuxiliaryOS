// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-spmi-regulator-test"

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/power/regulator/qcom/qcom-spmi-regulator/spmi-regulator.h"

#define SPMI_TEST_PAGE_SIZE 0x100U

struct spmi_test_fake{
	uint8_t regs[SPMI_TEST_PAGE_SIZE];
	uint16_t base;
	bool fail_read;
	unsigned reads;
};

static unsigned int spmi_test_passed;
static unsigned int spmi_test_failed;

#define check(condition,what) do{ \
	if(condition)spmi_test_passed++; \
	else{ \
		spmi_test_failed++; \
		log_error("FAIL: %s",what); \
	} \
}while(0)

static int spmi_test_fake_read(void*ctx,uint16_t addr,uint8_t*buf,size_t len){
	struct spmi_test_fake*fake=ctx;
	uint32_t offset;
	if(unlikely(!fake||!buf||!len))return EINVAL;
	if(fake->fail_read)return EIO;
	if(addr<fake->base)return EIO;
	offset=(uint32_t)addr-fake->base;
	if(offset+len>sizeof(fake->regs))return EIO;
	memcpy(buf,&fake->regs[offset],len);
	fake->reads++;
	return 0;
}

static void spmi_test_fake_init(
	struct spmi_test_fake*fake,uint16_t base,
	uint8_t revision,uint8_t type,uint8_t subtype
){
	memset(fake,0,sizeof(*fake));
	fake->base=base;
	fake->regs[SPMI_COMMON_REG_DIG_MAJOR_REV]=revision;
	fake->regs[SPMI_COMMON_REG_TYPE]=type;
	fake->regs[SPMI_COMMON_REG_SUBTYPE]=subtype;
}

static void spmi_test_vreg_init(
	struct spmi_regulator*vreg,const char*name,struct spmi_test_fake*fake
){
	memset(vreg,0,sizeof(*vreg));
	vreg->name=name;
	vreg->base=fake->base;
	vreg->io.ctx=fake;
	vreg->io.read=spmi_test_fake_read;
}

static const struct spmi_regulator_mapping*spmi_test_mapping(
	enum spmi_regulator_type type,enum spmi_regulator_subtype subtype
){
	return spmi_regulator_find_mapping((uint8_t)type,(uint8_t)subtype,0);
}

static const struct spmi_regulator_mapping*spmi_test_mapping_rev(
	enum spmi_regulator_type type,enum spmi_regulator_subtype subtype,
	uint32_t revision
){
	return spmi_regulator_find_mapping((uint8_t)type,(uint8_t)subtype,
		revision);
}

static unsigned spmi_test_total(
	enum spmi_regulator_type type,enum spmi_regulator_subtype subtype
){
	const struct spmi_regulator_mapping*mapping=spmi_test_mapping(type,subtype);
	return mapping?spmi_regulator_set_points_count(mapping->set_points):0;
}

static void spmi_test_tables(void){
	check(spmi_regulator_mapping_count==74,"mapping table size");
	for(size_t i=0;i<spmi_regulator_mapping_count;i++){
		const struct spmi_regulator_mapping*m=&spmi_regulator_mappings[i];
		const struct spmi_voltage_set_points*points=m->set_points;
		check(m->revision_min<=m->revision_max,"mapping revision order");
		check(m->hpm_min_load>=0,"mapping load is non-negative");
		if(!points)continue;
		check(points->count>0&&points->range,"mapping has voltage ranges");
		for(unsigned j=0;j<points->count;j++){
			const struct spmi_voltage_range*r=&points->range[j];
			check(r->step_uV>0,"range step is positive");
			check(r->max_uV>=r->min_uV,"range hardware limits");
			check(!r->step_uV||!((r->max_uV-r->min_uV)%r->step_uV),
				"range hardware step divides its span");
			if(r->set_point_max_uV){
				check(r->set_point_min_uV>=r->min_uV,
					"range set point minimum inside hardware");
				check(r->set_point_max_uV>=r->set_point_min_uV,
					"range set point order");
				check(r->set_point_max_uV<=r->max_uV,
					"range set point maximum inside hardware");
				check(!((r->set_point_min_uV-r->min_uV)%r->step_uV),
					"range set point minimum aligned to step");
				check(!((r->set_point_max_uV-r->min_uV)%r->step_uV),
					"range set point maximum aligned to step");
				check(r->n_voltages==
					(unsigned)((r->set_point_max_uV-
					r->set_point_min_uV)/r->step_uV)+1,
					"range voltage count");
			}else check(!r->n_voltages&&!r->set_point_min_uV,
				"unused range has no set points");
			if(j){
				const struct spmi_voltage_range*p=&points->range[j-1];
				if(p->set_point_max_uV&&r->set_point_min_uV)
					check(p->set_point_max_uV<
						r->set_point_min_uV,
						"set points increase across ranges");
			}
			for(unsigned k=0;k<j;k++)
				check(points->range[k].range_sel!=r->range_sel,
					"range selector is unique in one table");
		}
	}
	for(size_t i=0;i<spmi_regulator_mapping_count;i++){
		const struct spmi_regulator_mapping*a=&spmi_regulator_mappings[i];
		for(size_t j=i+1;j<spmi_regulator_mapping_count;j++){
			const struct spmi_regulator_mapping*b=&spmi_regulator_mappings[j];
			if(a->type!=b->type||a->subtype!=b->subtype)continue;
			check(a->revision_max<b->revision_min||
				b->revision_max<a->revision_min,
				"overlapping type/subtype revisions are unique");
		}
	}
	check(spmi_test_total(SPMI_REGULATOR_TYPE_BUCK,
		SPMI_REGULATOR_SUBTYPE_GP_CTL)==159,"SMPS selector count");
	check(spmi_test_total(SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_P150)==163,"PLDO selector count");
	check(spmi_test_total(SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_N600)==126,"N600 rev0 selector count");
	check(spmi_test_total(SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_N300)==64,"N300 selector count");
	check(spmi_test_total(SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_LN)==16,"LN LDO selector count");
	check(spmi_test_total(SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_L660_N300_ST)==124,
		"PM660 N600 selector count");
	check(spmi_test_total(SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_L660_P150)==256,
		"PM660 P150 selector count");
	check(spmi_test_total(SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_HT_N600_ST)==125,
		"PM660L HT N600 selector count");
	check(spmi_test_total(SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_HT_LVP150)==63,
		"PM660L HT LVP150 selector count");
	check(spmi_test_total(SPMI_REGULATOR_TYPE_BOOST,
		SPMI_REGULATOR_SUBTYPE_5V_BOOST)==32,"boost selector count");
}

static void spmi_test_match(void){
	struct spmi_test_fake fake,fake2;
	struct spmi_regulator vreg,vreg2;
	const struct spmi_regulator_mapping*mapping;
	int r;
	spmi_test_fake_init(&fake,0x1400,0,SPMI_REGULATOR_TYPE_BUCK,
		SPMI_REGULATOR_SUBTYPE_GP_CTL);
	spmi_test_vreg_init(&vreg,"s1",&fake);
	r=spmi_regulator_match(&vreg,0);
	check(r==0,"match a SMPS regulator");
	check(vreg.logical_type==SPMI_REGULATOR_LOGICAL_TYPE_SMPS,
		"SMPS logical type");
	check(vreg.ops==SPMI_REGULATOR_OPS_SMPS,"SMPS ops identity");
	check(vreg.n_voltages==159,"SMPS selector count after match");
	check(vreg.hpm_min_load==100000,"SMPS high power load");
	check(fake.reads==1,"match reads the version block once");

	spmi_test_fake_init(&fake,0x1400,0,SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_N600);
	r=spmi_regulator_match(&vreg,0);
	mapping=spmi_test_mapping(SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_N600);
	check(r==0&&mapping&&vreg.set_points==mapping->set_points,
		"N600 revision 0 uses the NLDO2 range set");
	check(vreg.n_voltages==126,"N600 revision 0 selector count");
	fake.regs[SPMI_COMMON_REG_DIG_MAJOR_REV]=1;
	r=spmi_regulator_match(&vreg,0);
	check(r==0&&vreg.n_voltages==94,
		"N600 revision 1 uses the NLDO3 range set");

	spmi_test_fake_init(&fake,0x1400,3,SPMI_REGULATOR_TYPE_BUCK,
		SPMI_REGULATOR_SUBTYPE_HFS430);
	r=spmi_regulator_match(&vreg,0);
	check(r==0&&vreg.n_voltages==216&&
		vreg.logical_type==SPMI_REGULATOR_LOGICAL_TYPE_HFS430,
		"HFS430 revision 3 uses the HFS430 row");
	fake.regs[SPMI_COMMON_REG_DIG_MAJOR_REV]=4;
	r=spmi_regulator_match(&vreg,0);
	check(r==0&&vreg.n_voltages==216&&
		vreg.logical_type==SPMI_REGULATOR_LOGICAL_TYPE_HFSMPS,
		"HFS430 revision 4 uses the HFSMPS row");

	spmi_test_fake_init(&fake,0x1400,0,0x7f,0x7f);
	vreg.logical_type=SPMI_REGULATOR_LOGICAL_TYPE_VS;
	r=spmi_regulator_match(&vreg,0);
	check(r==-ENODEV&&vreg.logical_type==SPMI_REGULATOR_LOGICAL_TYPE_VS,
		"unknown type is rejected without changing state");
	spmi_test_fake_init(&fake,0x1400,0,SPMI_REGULATOR_TYPE_LDO,0x7e);
	check(spmi_regulator_match(&vreg,0)==-ENODEV,
		"unknown LDO subtype is rejected");
	spmi_test_fake_init(&fake,0x1400,0,SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_N600);
	r=spmi_regulator_match(&vreg,0x0308);
	check(r==0&&vreg.logical_type==SPMI_REGULATOR_LOGICAL_TYPE_SMPS&&
		vreg.n_voltages==159,"forced type selects the reported row");
	r=spmi_regulator_match(&vreg,0x1c0a);
	check(r==0&&vreg.logical_type==SPMI_REGULATOR_LOGICAL_TYPE_FTSMPS426&&
		vreg.n_voltages==259,"forced FTSMPS426 type uses its range set");
	check(spmi_regulator_match(&vreg,0x1234)==-ENODEV,
		"unknown forced type is rejected");

	spmi_test_fake_init(&fake,0x1400,0,SPMI_REGULATOR_TYPE_BUCK,
		SPMI_REGULATOR_SUBTYPE_GP_CTL);
	fake.fail_read=true;
	vreg.logical_type=SPMI_REGULATOR_LOGICAL_TYPE_VS;
	check(spmi_regulator_match(&vreg,0)==-EIO&&
		vreg.logical_type==SPMI_REGULATOR_LOGICAL_TYPE_VS,
		"version read failure is not a match");

	spmi_test_fake_init(&fake,0x1400,0,SPMI_REGULATOR_TYPE_BUCK,
		SPMI_REGULATOR_SUBTYPE_GP_CTL);
	spmi_test_fake_init(&fake2,0x1700,0,SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_N300);
	spmi_test_vreg_init(&vreg,"s1",&fake);
	spmi_test_vreg_init(&vreg2,"l1",&fake2);
	check(spmi_regulator_match(&vreg,0)==0&&
		spmi_regulator_match(&vreg2,0)==0,
		"two PMIC base addresses match independently");
	check(vreg.logical_type==SPMI_REGULATOR_LOGICAL_TYPE_SMPS&&
		vreg2.logical_type==SPMI_REGULATOR_LOGICAL_TYPE_LDO,
		"matching does not leak between base addresses");
	vreg.base=0xffff;
	check(spmi_regulator_read_reg(&vreg,SPMI_COMMON_REG_DIG_MAJOR_REV,
		(uint8_t[5]){0},5)==-ERANGE,
		"register access past the 16-bit address space is rejected");
}

static void spmi_test_range_vreg(
	struct spmi_regulator*vreg,struct spmi_test_fake*fake,
	const struct spmi_regulator_mapping*mapping
){
	spmi_test_vreg_init(vreg,"range",fake);
	vreg->set_points=mapping->set_points;
	vreg->n_voltages=spmi_regulator_set_points_count(mapping->set_points);
	vreg->logical_type=mapping->logical_type;
}

static void spmi_test_ranges(void){
	struct spmi_test_fake fake;
	struct spmi_regulator vreg;
	const struct spmi_regulator_mapping*mapping;
	const struct spmi_voltage_range*range;
	uint8_t range_sel,voltage_sel;
	spmi_test_fake_init(&fake,0x1400,0,0,0);
	mapping=spmi_test_mapping(SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_N600);
	spmi_test_range_vreg(&vreg,&fake,mapping);
	check(spmi_regulator_sw_selector_to_hw(&vreg,0,&range_sel,
		&voltage_sel)==0&&range_sel==1&&voltage_sel==0,
		"NLDO2 first selector maps to the preferred range");
	check(spmi_regulator_sw_selector_to_hw(&vreg,63,&range_sel,
		&voltage_sel)==0&&range_sel==1&&voltage_sel==63,
		"NLDO2 range boundary selector");
	check(spmi_regulator_sw_selector_to_hw(&vreg,64,&range_sel,
		&voltage_sel)==0&&range_sel==2&&voltage_sel==2,
		"NLDO2 selector skips the unused range and hw hole");
	check(spmi_regulator_sw_selector_to_hw(&vreg,125,&range_sel,
		&voltage_sel)==0&&range_sel==2&&voltage_sel==63,
		"NLDO2 last selector");
	check(spmi_regulator_sw_selector_to_hw(&vreg,126,&range_sel,
		&voltage_sel)==-EINVAL,"NLDO2 selector past the end is rejected");
	range=&vreg.set_points->range[1];
	check(spmi_regulator_hw_selector_to_sw(&vreg,0,range)==0,
		"NLDO2 first hw selector");
	check(spmi_regulator_hw_selector_to_sw(&vreg,63,range)==63,
		"NLDO2 last hw selector in range 1");
	range=&vreg.set_points->range[2];
	check(spmi_regulator_hw_selector_to_sw(&vreg,2,range)==64,
		"NLDO2 first valid hw selector in range 2");
	check(spmi_regulator_hw_selector_to_sw(&vreg,63,range)==125,
		"NLDO2 last hw selector in range 2");
	check(spmi_regulator_hw_selector_to_sw(&vreg,0,range)==-EINVAL&&
		spmi_regulator_hw_selector_to_sw(&vreg,1,range)==-EINVAL,
		"NLDO2 hw selectors below the set point are rejected");
	check(spmi_regulator_hw_selector_to_sw(&vreg,64,range)==-EINVAL,
		"NLDO2 hw selector above the set point is rejected");
	check(spmi_regulator_hw_selector_to_sw(&vreg,0,
		&vreg.set_points->range[0])==-EINVAL,
		"NLDO2 unused hw range cannot be decoded");

	mapping=spmi_test_mapping(SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_P150);
	spmi_test_range_vreg(&vreg,&fake,mapping);
	check(vreg.n_voltages==163,"PLDO total selectors");
	check(spmi_regulator_sw_selector_to_hw(&vreg,0,&range_sel,
		&voltage_sel)==0&&range_sel==2&&voltage_sel==0,
		"PLDO first selector");
	check(spmi_regulator_sw_selector_to_hw(&vreg,63,&range_sel,
		&voltage_sel)==0&&range_sel==2&&voltage_sel==63,
		"PLDO range 2 boundary");
	check(spmi_regulator_sw_selector_to_hw(&vreg,64,&range_sel,
		&voltage_sel)==0&&range_sel==3&&voltage_sel==2,
		"PLDO range 3 skips hardware holes");
	check(spmi_regulator_sw_selector_to_hw(&vreg,126,&range_sel,
		&voltage_sel)==0&&range_sel==4&&voltage_sel==27,
		"PLDO range 4 skips hardware holes");
	check(spmi_regulator_sw_selector_to_hw(&vreg,162,&range_sel,
		&voltage_sel)==0&&range_sel==4&&voltage_sel==63,
		"PLDO last selector");
	check(spmi_regulator_sw_selector_to_hw(&vreg,163,&range_sel,
		&voltage_sel)==-EINVAL,"PLDO selector past the end");
	check(spmi_regulator_list_voltage(&vreg,0)==750000&&
		spmi_regulator_list_voltage(&vreg,63)==1537500,
		"PLDO list voltage in range 2");
	check(spmi_regulator_list_voltage(&vreg,64)==1550000&&
		spmi_regulator_list_voltage(&vreg,125)==3075000,
		"PLDO list voltage in range 3");
	check(spmi_regulator_list_voltage(&vreg,126)==3100000&&
		spmi_regulator_list_voltage(&vreg,162)==4900000,
		"PLDO list voltage in range 4");
	check(spmi_regulator_list_voltage(&vreg,163)==-EINVAL,
		"PLDO list voltage past the end");
	range=&vreg.set_points->range[0];
	check(spmi_regulator_hw_selector_to_sw(&vreg,63,range)==63&&
		spmi_regulator_hw_selector_to_sw(&vreg,64,range)==-EINVAL,
		"PLDO hw selector hole above range 2 is rejected");
	range=&vreg.set_points->range[2];
	check(spmi_regulator_hw_selector_to_sw(&vreg,27,range)==126&&
		spmi_regulator_hw_selector_to_sw(&vreg,63,range)==162,
		"PLDO range 4 hw selectors");
	check(spmi_regulator_hw_selector_to_sw(&vreg,26,range)==-EINVAL,
		"PLDO range 4 hw hole below the set point is rejected");

	mapping=spmi_test_mapping(SPMI_REGULATOR_TYPE_BUCK,
		SPMI_REGULATOR_SUBTYPE_GP_CTL);
	spmi_test_range_vreg(&vreg,&fake,mapping);
	check(spmi_regulator_sw_selector_to_hw(&vreg,95,&range_sel,
		&voltage_sel)==0&&range_sel==0&&voltage_sel==95,
		"SMPS range 0 boundary");
	check(spmi_regulator_sw_selector_to_hw(&vreg,96,&range_sel,
		&voltage_sel)==0&&range_sel==1&&voltage_sel==1,
		"SMPS range 1 skips its hw hole");
	check(spmi_regulator_sw_selector_to_hw(&vreg,158,&range_sel,
		&voltage_sel)==0&&range_sel==1&&voltage_sel==63,
		"SMPS last selector");
	range=&vreg.set_points->range[1];
	check(spmi_regulator_hw_selector_to_sw(&vreg,0,range)==-EINVAL&&
		spmi_regulator_hw_selector_to_sw(&vreg,1,range)==96,
		"SMPS range 1 hw hole is rejected");
}

static void spmi_test_map(void){
	struct spmi_test_fake fake;
	struct spmi_regulator vreg;
	const struct spmi_regulator_mapping*mapping;
	spmi_test_fake_init(&fake,0x1400,0,0,0);
	mapping=spmi_test_mapping(SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_P150);
	spmi_test_range_vreg(&vreg,&fake,mapping);
	fake.regs[SPMI_COMMON_REG_VOLTAGE_RANGE]=2;
	check(spmi_regulator_map_voltage(&vreg,750000,750000)==0,
		"map the first PLDO voltage");
	check(spmi_regulator_map_voltage(&vreg,1500000,1500000)==60,
		"map an exact PLDO voltage");
	check(spmi_regulator_map_voltage(&vreg,1500001,1512500)==61,
		"map rounds up to the next PLDO set point");
	check(spmi_regulator_map_voltage(&vreg,700000,760000)==0,
		"map clamps a low request when the minimum is allowed");
	check(spmi_regulator_map_voltage(&vreg,400000,700000)==-EINVAL,
		"map rejects a request below the settable minimum");
	check(spmi_regulator_map_voltage(&vreg,4900001,5000000)==-EINVAL,
		"map rejects a request above the settable maximum");
	check(spmi_regulator_map_voltage(&vreg,1000000,999999)==-EINVAL,
		"map rejects an inverted range");
	check(spmi_regulator_map_voltage(&vreg,1537501,1549999)==-EINVAL,
		"map rejects a voltage in the physical PLDO hole");
	check(spmi_regulator_map_voltage(&vreg,1540000,1550000)==64,
		"map snaps a voltage in the PLDO hole up when allowed");
	fake.fail_read=true;
	check(spmi_regulator_map_voltage(&vreg,1500000,1500000)==-EIO,
		"map does not ignore a range read failure");
	fake.fail_read=false;

	fake.regs[SPMI_COMMON_REG_VOLTAGE_RANGE]=0;
	mapping=spmi_test_mapping(SPMI_REGULATOR_TYPE_BUCK,
		SPMI_REGULATOR_SUBTYPE_GP_CTL);
	spmi_test_range_vreg(&vreg,&fake,mapping);
	check(spmi_regulator_map_voltage(&vreg,375000,375000)==0,
		"map the first SMPS voltage");
	check(spmi_regulator_map_voltage(&vreg,3125000,3125000)==158,
		"map the last SMPS voltage");
	check(spmi_regulator_map_voltage(&vreg,1563000,1574000)==-EINVAL,
		"map rejects a voltage in the SMPS hole");
	check(spmi_regulator_map_voltage(&vreg,1562501,1575000)==96,
		"map snaps the SMPS hole up when allowed");

	fake.regs[SPMI_COMMON_REG_VOLTAGE_RANGE]=1;
	mapping=spmi_test_mapping(SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_N600);
	spmi_test_range_vreg(&vreg,&fake,mapping);
	check(spmi_regulator_map_voltage(&vreg,768750,768750)==63,
		"map the end of the NLDO2 preferred range");
	check(spmi_regulator_map_voltage(&vreg,768751,775000)==64,
		"map crosses from NLDO2 range 1 to range 2");
}

static void spmi_test_slew(void){
	struct spmi_test_fake fake;
	struct spmi_regulator vreg;
	const struct spmi_regulator_mapping*mapping;
	spmi_test_fake_init(&fake,0x1400,0,0,0);
	fake.regs[SPMI_COMMON_REG_VOLTAGE_RANGE]=0;
	mapping=spmi_test_mapping(SPMI_REGULATOR_TYPE_BUCK,
		SPMI_REGULATOR_SUBTYPE_GP_CTL);
	spmi_test_range_vreg(&vreg,&fake,mapping);
	fake.regs[SPMI_COMMON_REG_STEP_CTRL]=(1<<
		SPMI_FTSMPS_STEP_CTRL_STEP_SHIFT)|1;
	check(spmi_regulator_slew_rate(&vreg)==0&&vreg.slew_rate==9600,
		"SMPS slew rate from the step control register");
	fake.regs[SPMI_COMMON_REG_STEP_CTRL]=0;
	mapping=spmi_test_mapping(SPMI_REGULATOR_TYPE_BUCK,
		SPMI_REGULATOR_SUBTYPE_HFS430);
	spmi_test_range_vreg(&vreg,&fake,mapping);
	check(spmi_regulator_slew_rate(&vreg)==0&&vreg.slew_rate==5818,
		"HFS430 slew rate uses its reference clock");
	fake.regs[SPMI_COMMON_REG_STEP_CTRL]=0;
	mapping=spmi_test_mapping(SPMI_REGULATOR_TYPE_FTS,
		SPMI_REGULATOR_SUBTYPE_FTS426_CTL);
	spmi_test_range_vreg(&vreg,&fake,mapping);
	check(spmi_regulator_slew_rate(&vreg)==0&&vreg.slew_rate==8727,
		"FTSMPS426 slew rate");
	fake.regs[SPMI_HFSMPS_REG_STEP_CTRL]=2;
	mapping=spmi_test_mapping_rev(SPMI_REGULATOR_TYPE_BUCK,
		SPMI_REGULATOR_SUBTYPE_HFSMPS_510,4);
	spmi_test_range_vreg(&vreg,&fake,mapping);
	check(spmi_regulator_slew_rate(&vreg)==0&&vreg.slew_rate==9600,
		"HFSMPS slew rate uses the divider register");
	fake.fail_read=true;
	check(spmi_regulator_slew_rate(&vreg)==-EIO,
		"slew rate read failure is propagated");
	fake.fail_read=false;
	vreg.logical_type=SPMI_REGULATOR_LOGICAL_TYPE_LDO;
	vreg.slew_rate=123;
	check(spmi_regulator_slew_rate(&vreg)==0&&vreg.slew_rate==123,
		"unsupported type leaves the slew rate untouched");
}

static int qcom_spmi_regulator_selftest(void){
	spmi_test_tables();
	spmi_test_match();
	spmi_test_ranges();
	spmi_test_map();
	spmi_test_slew();
	log_info("Qualcomm SPMI regulator self test: %u passed, %u failed",
		spmi_test_passed,spmi_test_failed);
	return spmi_test_failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_spmi_regulator,"qcom-spmi-regulator",
	"Qualcomm SPMI regulator type, revision and voltage range mapping",
	qcom_spmi_regulator_selftest,SELFTEST_DEFAULT);
