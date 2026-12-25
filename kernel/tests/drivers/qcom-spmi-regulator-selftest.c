// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-spmi-regulator-test"

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>
#include<kernel/soc/spmi.h>
#include"../../drivers/power/regulator/qcom/qcom-spmi-regulator/spmi-regulator.h"

#define SPMI_TEST_PAGE_SIZE 0x100U

struct spmi_test_fake{
	uint8_t regs[SPMI_TEST_PAGE_SIZE];
	uint16_t base;
	bool fail_read;
	bool fail_write;
	unsigned reads;
	unsigned writes;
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

static int spmi_test_fake_write(
	void*ctx,uint16_t addr,const uint8_t*buf,size_t len
){
	struct spmi_test_fake*fake=ctx;
	uint32_t offset;
	if(unlikely(!fake||!buf||!len))return EINVAL;
	if(fake->fail_write)return EIO;
	if(addr<fake->base)return EIO;
	offset=(uint32_t)addr-fake->base;
	if(offset+len>sizeof(fake->regs))return EIO;
	memcpy(&fake->regs[offset],buf,len);
	fake->writes++;
	return 0;
}

static int spmi_test_fake_update(
	void*ctx,uint16_t addr,uint8_t mask,uint8_t val
){
	struct spmi_test_fake*fake=ctx;
	uint32_t offset;
	if(unlikely(!fake))return EINVAL;
	if(fake->fail_write)return EIO;
	if(addr<fake->base)return EIO;
	offset=(uint32_t)addr-fake->base;
	if(offset>=sizeof(fake->regs))return EIO;
	fake->regs[offset]=(uint8_t)((fake->regs[offset]&~mask)|(val&mask));
	fake->writes++;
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
	vreg->io.write=spmi_test_fake_write;
	vreg->io.update_bits=spmi_test_fake_update;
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

static void spmi_test_ramp(void){
	struct spmi_test_fake fake;
	struct spmi_regulator vreg;
	const struct spmi_regulator_mapping*mapping;
	uint64_t delay;
	spmi_test_fake_init(&fake,0x1400,0,0,0);
	fake.regs[SPMI_COMMON_REG_VOLTAGE_RANGE]=0;
	mapping=spmi_test_mapping(SPMI_REGULATOR_TYPE_BUCK,
		SPMI_REGULATOR_SUBTYPE_GP_CTL);
	spmi_test_range_vreg(&vreg,&fake,mapping);
	vreg.slew_rate=1000;
	check(spmi_regulator_ramp_time_us(&vreg,0,96,&delay)==0&&delay==1200,
		"ramp time covers the SMPS range crossing");
	vreg.slew_rate=9600;
	check(spmi_regulator_ramp_time_us(&vreg,0,96,&delay)==0&&delay==125,
		"ramp time uses the measured slew rate");
	check(spmi_regulator_ramp_time_us(&vreg,96,0,&delay)==0&&delay==0,
		"a voltage decrease needs no ramp wait");
	check(spmi_regulator_ramp_time_us(&vreg,42,42,&delay)==0&&delay==0,
		"an unchanged selector needs no ramp wait");
	check(spmi_regulator_ramp_time_us(&vreg,0,159,&delay)==-EINVAL,
		"ramp time rejects a selector past the table");
	vreg.slew_rate=0;
	check(spmi_regulator_ramp_time_us(&vreg,0,96,&delay)==0&&delay==0,
		"an unknown slew rate does not reject the voltage change");
	check(spmi_regulator_ramp_time_us(&vreg,0,96,NULL)==-EINVAL,
		"ramp time requires an output pointer");
}

#define SPMI_TEST_CONFIG_TREE_SIZE 4096U

static bool spmi_test_config_lookup(
	fdt*tree,const char*path,of_node*out
){
	int node;
	if(!out||!path)return false;
	if((node=of_path_offset(*tree,path))<0)return false;
	out->fdt=tree;
	out->node=node;
	out->match=NULL;
	return true;
}

static of_node spmi_test_config_node(
	fdt*tree,int root,const char*name
){
	int node=fdt_add_subnode(*tree,root,name);
	of_node out={0};
	if(node<0)return out;
	out.fdt=tree;
	out.node=node;
	return out;
}

static void spmi_test_config(void){
	static uint8_t storage[SPMI_TEST_CONFIG_TREE_SIZE];
	fdt tree=storage;
	struct spmi_test_fake fake;
	struct spmi_regulator vreg;
	of_node node,node2,node3,node4;
	int root;
	memset(storage,0,sizeof(storage));
	if(fdt_create_empty_tree(tree,sizeof(storage))){
		check(false,"build the SPMI config fixture");
		return;
	}
	if((root=of_path_offset(tree,"/"))<0){
		check(false,"find the SPMI config root");
		return;
	}
	node=spmi_test_config_node(&tree,root,"ldo");
	node2=spmi_test_config_node(&tree,root,"vs");
	node3=spmi_test_config_node(&tree,root,"constraints");
	node4=spmi_test_config_node(&tree,root,"broken");
	check(node.fdt&&node2.fdt&&node3.fdt&&node4.fdt,
		"add SPMI config nodes");
	if(!spmi_test_config_lookup(&tree,"/ldo",&node)){
		check(false,"look up the LDO config node");
		return;
	}

	spmi_test_fake_init(&fake,0x4000,0,SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_P150);
	spmi_test_vreg_init(&vreg,"l1",&fake);
	vreg.logical_type=SPMI_REGULATOR_LOGICAL_TYPE_LDO;
	check(spmi_regulator_config_init(&vreg,&node)==0&&
	      fake.reads==0&&fake.writes==0,
		"absent configuration properties leave the rail untouched");

	fake.regs[SPMI_COMMON_REG_VOLTAGE_RANGE]=0xaa;
	fake.regs[SPMI_COMMON_REG_MODE]=0x00;
	fake.regs[SPMI_COMMON_REG_ENABLE]=0xa0;
	fake.regs[0x47]=0x55;
	if(fdt_setprop_u32(tree,node.node,"qcom,pin-ctrl-enable",0x05)||
	   fdt_setprop_u32(tree,node.node,"qcom,pin-ctrl-hpm",0x12)){
		check(false,"set the SPMI pin control properties");
		return;
	}
	check(spmi_regulator_config_init(&vreg,&node)==0,
		"apply the SPMI pin control properties");
	check(fake.regs[SPMI_COMMON_REG_VOLTAGE_RANGE]==0xaa&&
	      fake.regs[SPMI_COMMON_REG_ENABLE]==0xa5&&
	      fake.regs[SPMI_COMMON_REG_MODE]==0x12&&fake.regs[0x47]==0x55,
		"pin control updates only its masks and preserves the block");
	if(fdt_setprop_u32(tree,node.node,"qcom,pin-ctrl-enable",0x20)){
		check(false,"set an out-of-range pin control property");
		return;
	}
	check(spmi_regulator_config_init(&vreg,&node)==-EINVAL,
		"pin control enable rejects undefined bits");
	if(fdt_setprop_u32(tree,node.node,"qcom,pin-ctrl-enable",0x05)||
	   fdt_setprop_u32(tree,node.node,"qcom,pin-ctrl-hpm",0x40)){
		check(false,"set an out-of-range HPM property");
		return;
	}
	check(spmi_regulator_config_init(&vreg,&node)==-EINVAL,
		"pin control HPM rejects undefined bits");
	if(fdt_setprop_u32(tree,node.node,"qcom,pin-ctrl-hpm",0x12)){
		check(false,"restore the HPM property");
		return;
	}

	if(!spmi_test_config_lookup(&tree,"/vs",&node2)){
		check(false,"look up the VS config node");
		return;
	}
	spmi_test_fake_init(&fake,0x4000,0,SPMI_REGULATOR_TYPE_VS,
		SPMI_REGULATOR_SUBTYPE_LV100);
	spmi_test_vreg_init(&vreg,"vs",&fake);
	vreg.logical_type=SPMI_REGULATOR_LOGICAL_TYPE_VS;
	fake.regs[SPMI_VS_REG_SOFT_START]=0x80;
	if(fdt_setprop_u32(tree,node2.node,"qcom,vs-soft-start-strength",3)){
		check(false,"set the VS soft start strength");
		return;
	}
	check(spmi_regulator_config_init(&vreg,&node2)==0&&
	      fake.regs[SPMI_VS_REG_SOFT_START]==0x83,
		"VS soft start strength preserves the enable bit");
	if(fdt_setprop_u32(tree,node2.node,"qcom,vs-soft-start-strength",4)){
		check(false,"set the default VS soft start strength");
		return;
	}
	check(spmi_regulator_config_init(&vreg,&node2)==0&&
	      fake.regs[SPMI_VS_REG_SOFT_START]==0x83&&fake.writes==1,
		"the hardware default VS strength is not written");
	if(fdt_setprop_u32(tree,node2.node,"qcom,vs-soft-start-strength",5)){
		check(false,"set an out-of-range VS soft start strength");
		return;
	}
	check(spmi_regulator_config_init(&vreg,&node2)==-EINVAL,
		"VS soft start strength rejects an out-of-range value");

	if(!spmi_test_config_lookup(&tree,"/constraints",&node3)){
		check(false,"look up the constraint config node");
		return;
	}
	spmi_test_fake_init(&fake,0x4000,0,SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_N600);
	spmi_test_vreg_init(&vreg,"l2",&fake);
	vreg.logical_type=SPMI_REGULATOR_LOGICAL_TYPE_LDO;
	fake.regs[SPMI_COMMON_REG_PULL_DOWN]=0x01;
	fake.regs[SPMI_COMMON_REG_SOFT_START]=0x02;
	if(fdt_setprop(tree,node3.node,"regulator-pull-down",NULL,0)||
	   fdt_setprop(tree,node3.node,"regulator-soft-start",NULL,0)){
		check(false,"set the generic regulator constraints");
		return;
	}
	check(spmi_regulator_config_init(&vreg,&node3)==0&&
	      fake.regs[SPMI_COMMON_REG_PULL_DOWN]==0x81&&
	      fake.regs[SPMI_COMMON_REG_SOFT_START]==0x82,
		"generic pull-down and soft-start enable only their masks");

	if(!spmi_test_config_lookup(&tree,"/broken",&node4)){
		check(false,"look up the broken config node");
		return;
	}
	spmi_test_fake_init(&fake,0x4000,0,SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_P150);
	spmi_test_vreg_init(&vreg,"l3",&fake);
	vreg.logical_type=SPMI_REGULATOR_LOGICAL_TYPE_LDO;
	if(fdt_setprop_u32(tree,node4.node,"qcom,pin-ctrl-enable",0x01)){
		check(false,"set the broken pin control property");
		return;
	}
	fake.fail_read=true;
	check(spmi_regulator_config_init(&vreg,&node4)==-EIO,
		"configuration read failures are propagated");
	fake.fail_read=false;
	fake.fail_write=true;
	check(spmi_regulator_config_init(&vreg,&node4)==-EIO,
		"configuration write failures are propagated");
	fake.fail_write=false;
	if(fdt_delprop(tree,node4.node,"qcom,pin-ctrl-enable")||
	   fdt_setprop_u32(tree,node4.node,"qcom,vs-soft-start-strength",1)){
		check(false,"set the broken VS soft start property");
		return;
	}
	vreg.logical_type=SPMI_REGULATOR_LOGICAL_TYPE_VS;
	fake.fail_write=true;
	check(spmi_regulator_config_init(&vreg,&node4)==-EIO,
		"soft start update failures are propagated");
	fake.fail_write=false;
}

#define SPMI_TEST_MAX_SIDS 16U
#define SPMI_TEST_MAX_REGS 192U
#define SPMI_TEST_TREE_SIZE 8192U

struct spmi_test_reg{
	uint16_t addr;
	uint8_t value;
};

struct spmi_test_sid{
	struct spmi_test_reg regs[SPMI_TEST_MAX_REGS];
	unsigned count;
};

struct spmi_test_ctrl{
	spmi_controller controller;
	struct spmi_test_sid sids[SPMI_TEST_MAX_SIDS];
	bool fail_read;
	bool fail_write;
	int fail_sid;
	unsigned reads;
	unsigned writes;
	uint16_t unowned_base;
	unsigned unowned_reads;
};

static int spmi_test_ctrl_fail(struct spmi_test_ctrl*fake,uint8_t sid){
	if(sid>=SPMI_TEST_MAX_SIDS)return EINVAL;
	if(fake->fail_sid>=0&&fake->fail_sid==sid)return EIO;
	return 0;
}

static struct spmi_test_reg*spmi_test_ctrl_lookup(
	struct spmi_test_ctrl*fake,uint8_t sid,uint16_t addr,bool create
){
	struct spmi_test_sid*state;
	if(sid>=SPMI_TEST_MAX_SIDS)return NULL;
	state=&fake->sids[sid];
	for(unsigned i=0;i<state->count;i++)
		if(state->regs[i].addr==addr)return &state->regs[i];
	if(!create||state->count>=SPMI_TEST_MAX_REGS)return NULL;
	state->regs[state->count].addr=addr;
	state->regs[state->count].value=0;
	return &state->regs[state->count++];
}

static int spmi_test_ctrl_read(
	spmi_controller*controller,uint8_t opcode,uint8_t sid,
	uint16_t address,uint8_t*buffer,size_t length
){
	struct spmi_test_ctrl*fake=(struct spmi_test_ctrl*)controller;
	int r;
	(void)opcode;
	if(fake->unowned_base&&(address&0xff00U)==fake->unowned_base){
		fake->unowned_reads++;
		return EPERM;
	}
	if(fake->fail_read)return EIO;
	if((r=spmi_test_ctrl_fail(fake,sid)))return r;
	for(size_t i=0;i<length;i++){
		struct spmi_test_reg*reg=spmi_test_ctrl_lookup(fake,sid,
			(uint16_t)(address+i),false);
		buffer[i]=reg?reg->value:0;
	}
	fake->reads++;
	return 0;
}

static int spmi_test_ctrl_write(
	spmi_controller*controller,uint8_t opcode,uint8_t sid,
	uint16_t address,const uint8_t*buffer,size_t length
){
	struct spmi_test_ctrl*fake=(struct spmi_test_ctrl*)controller;
	int r;
	(void)opcode;
	if(fake->fail_write)return EIO;
	if((r=spmi_test_ctrl_fail(fake,sid)))return r;
	for(size_t i=0;i<length;i++){
		struct spmi_test_reg*reg=spmi_test_ctrl_lookup(fake,sid,
			(uint16_t)(address+i),true);
		if(!reg)return ENOSPC;
		reg->value=buffer[i];
	}
	fake->writes++;
	return 0;
}

static bool spmi_test_ctrl_owned(spmi_controller*controller,uint8_t sid,uint16_t address){
	struct spmi_test_ctrl*fake=(struct spmi_test_ctrl*)controller;
	(void)sid;
	return !fake->unowned_base||(address&0xff00U)!=fake->unowned_base;
}

static const spmi_controller_ops spmi_test_ctrl_ops={
	.read=spmi_test_ctrl_read,
	.write=spmi_test_ctrl_write,
	.address_owned=spmi_test_ctrl_owned,
};

static void spmi_test_ctrl_set(
	struct spmi_test_ctrl*fake,uint8_t sid,uint16_t addr,uint8_t value
){
	struct spmi_test_reg*reg=spmi_test_ctrl_lookup(fake,sid,addr,true);
	if(reg)reg->value=value;
}

static uint8_t spmi_test_ctrl_get(
	struct spmi_test_ctrl*fake,uint8_t sid,uint16_t addr
){
	struct spmi_test_reg*reg=spmi_test_ctrl_lookup(fake,sid,addr,false);
	return reg?reg->value:0;
}

static void spmi_test_ctrl_version(
	struct spmi_test_ctrl*fake,uint8_t sid,uint16_t base,
	uint8_t revision,uint8_t type,uint8_t subtype
){
	spmi_test_ctrl_set(fake,sid,(uint16_t)(base+
		SPMI_COMMON_REG_DIG_MAJOR_REV),revision);
	spmi_test_ctrl_set(fake,sid,(uint16_t)(base+SPMI_COMMON_REG_TYPE),type);
	spmi_test_ctrl_set(fake,sid,(uint16_t)(base+SPMI_COMMON_REG_SUBTYPE),
		subtype);
}

typedef struct spmi_test_fixture{
	uint8_t storage[SPMI_TEST_TREE_SIZE];
	fdt tree;
	int controller_node;
	struct spmi_test_ctrl*fake;
	bool controller_registered;
	device*devices[4];
	unsigned device_count;
}spmi_test_fixture;

extern driver qcom_spmi_regulator_driver;

static const of_match*spmi_test_driver_match(const char*compatible){
	for(const of_match*match=qcom_spmi_regulator_driver.of;
	    match&&match->compatible;match++)
		if(!strcmp(match->compatible,compatible))return match;
	return NULL;
}

static int spmi_test_fixture_init(spmi_test_fixture*fixture){
	int root;
	memset(fixture,0,sizeof(*fixture));
	if(fdt_create_empty_tree(fixture->storage,
	   sizeof(fixture->storage))!=0)return ENOMEM;
	fixture->tree=fixture->storage;
	if((root=of_path_offset(fixture->tree,"/"))<0)return EINVAL;
	fixture->controller_node=fdt_add_subnode(fixture->tree,root,"spmi");
	if(fixture->controller_node<0)return -fixture->controller_node;
	if(fdt_setprop_string(fixture->tree,fixture->controller_node,
	   "compatible","qcom,spmi-pmic-arb"))return EINVAL;
	if(fdt_setprop_u32(fixture->tree,fixture->controller_node,
	   "#address-cells",1))return EINVAL;
	return fdt_setprop_u32(fixture->tree,fixture->controller_node,
		"#size-cells",0)?EINVAL:0;
}

static int spmi_test_fixture_controller(
	spmi_test_fixture*fixture,struct spmi_test_ctrl*fake
){
	memset(fake,0,sizeof(*fake));
	fake->fail_sid=-1;
	fake->controller.dev=fixture->device_count?
		fixture->devices[0]:NULL;
	fake->controller.node=(of_node){
		.fdt=&fixture->tree,
		.node=fixture->controller_node,
	};
	fake->controller.ops=&spmi_test_ctrl_ops;
	fake->controller.max_transfer=8;
	fixture->fake=fake;
	if(spmi_controller_register(&fake->controller))return EIO;
	fixture->controller_registered=true;
	return 0;
}

static int spmi_test_fixture_add_pmic(
	spmi_test_fixture*fixture,uint32_t sid,const char*compatible,
	device*dev,int*node_out
){
	char name[16];
	int pmic,regs;
	snprintf(name,sizeof(name),"pmic@%u",sid);
	if((pmic=fdt_add_subnode(fixture->tree,fixture->controller_node,
	   name))<0)return -pmic;
	if(fdt_setprop_u32(fixture->tree,pmic,"reg",sid))return EINVAL;
	if(fdt_setprop_u32(fixture->tree,pmic,"#address-cells",1))
		return EINVAL;
	if(fdt_setprop_u32(fixture->tree,pmic,"#size-cells",0))return EINVAL;
	if((regs=fdt_add_subnode(fixture->tree,pmic,"regulators"))<0)
		return -regs;
	if(fdt_setprop_string(fixture->tree,regs,"compatible",compatible))
		return EINVAL;
	memset(dev,0,sizeof(*dev));
	dev->of=(of_node){
		.match=(of_match*)spmi_test_driver_match(compatible),
		.fdt=&fixture->tree,
		.node=regs,
	};
	dev->data=zalloc(qcom_spmi_regulator_driver.data_size);
	if(!dev->data)return ENOMEM;
	fixture->devices[fixture->device_count++]=dev;
	if(node_out)*node_out=regs;
	return 0;
}

static int spmi_test_fixture_add_rail(
	spmi_test_fixture*fixture,int regs,const char*name,
	const char*regulator_name,bool enabled
){
	int node=fdt_add_subnode(fixture->tree,regs,name);
	if(node<0)return -node;
	if(fdt_setprop_string(fixture->tree,node,"regulator-name",
	   regulator_name))return EINVAL;
	if(!enabled&&fdt_setprop_string(fixture->tree,node,"status",
	   "disabled"))return EINVAL;
	return 0;
}

static void spmi_test_fixture_destroy(spmi_test_fixture*fixture){
	if(fixture->controller_registered){
		spmi_controller_unregister(&fixture->fake->controller);
		fixture->controller_registered=false;
	}
	for(unsigned i=0;i<fixture->device_count;i++){
		free(fixture->devices[i]->data);
		fixture->devices[i]->data=NULL;
	}
	fixture->device_count=0;
}

static struct spmi_regulator*spmi_test_rail(
	spmi_regulator_data*data,const char*name
){
	for(size_t i=0;i<data->count;i++)
		if(!strcmp(data->rails[i]->name,name))return data->rails[i];
	return NULL;
}

static void spmi_test_fixture_refresh(
	spmi_test_fixture*fixture,device*dev,const char*path
){
	int node=of_path_offset(fixture->tree,path);
	if(node>=0)dev->of.node=node;
}

static void spmi_test_driver_tables(void){
	const of_match*match=spmi_test_driver_match("qcom,pm8916-regulators");
	const struct spmi_regulator_table*table=match?match->data:NULL;
	check(match&&table,"match the PM8916 SPMI regulator table");
	check(table&&table->num_rails==22,
		"PM8916 exposes 22 SPMI regulator entries");
	if(table&&table->num_rails==22){
		check(!strcmp(table->rails[0].name,"s1")&&
		      table->rails[0].base==0x1400&&
		      !strcmp(table->rails[0].supply,"vdd_s1"),
			"PM8916 s1 base and supply");
		check(!strcmp(table->rails[21].name,"l18")&&
		      table->rails[21].base==0x5100&&
		      !strcmp(table->rails[21].supply,
			"vdd_l9_l10_l12_l13_l17_l18"),
			"PM8916 l18 base and shared supply");
	}
	match=spmi_test_driver_match("qcom,pm8005-regulators");
	table=match?match->data:NULL;
	check(match&&table&&table->num_rails==4,
		"PM8005 exposes four SPMI regulator entries");
	if(table&&table->num_rails==4)
		check(!strcmp(table->rails[3].name,"s4")&&
		      table->rails[3].base==0x1d00,
			"PM8005 s4 base");
	match=spmi_test_driver_match("qcom,pm660-regulators");
	table=match?match->data:NULL;
	check(match&&table&&table->num_rails==24,
		"PM660 exposes 24 SPMI regulator entries");
	if(table&&table->num_rails==24){
		check(!strcmp(table->rails[9].name,"l5")&&
		      table->rails[9].base==0x4400,
			"PM660 skips the inaccessible l4 rail");
		check(!strcmp(table->rails[23].name,"l19")&&
		      table->rails[23].base==0x5200&&
		      !strcmp(table->rails[23].supply,
			"vdd_l15_l16_l17_l18_l19"),
			"PM660 l19 base and shared supply");
	}
	match=spmi_test_driver_match("qcom,pm660l-regulators");
	table=match?match->data:NULL;
	check(match&&table&&table->num_rails==15,
		"PM660L exposes 15 SPMI regulator entries");
	if(table&&table->num_rails==15){
		check(!strcmp(table->rails[5].name,"l1")&&
		      !strcmp(table->rails[5].supply,"vdd_l1_l9_l10"),
			"PM660L l1 supply");
		check(!strcmp(table->rails[14].name,"l10")&&
		      table->rails[14].base==0x4900,
			"PM660L l10 base");
	}
	check(!spmi_test_driver_match("qcom,rpm-pm8916-regulators"),
		"do not claim RPM-SMD regulator bindings");
}

static void spmi_test_probe_ops(void){
	static spmi_test_fixture fixture;
	static struct spmi_test_ctrl fake;
	device dev,dev5;
	spmi_regulator_data*data;
	struct spmi_regulator*vreg,*vreg5;
	regulator*consumer;
	int regs,regs5,r;
	uint8_t value;
	bool bypass;
	memset(&dev,0,sizeof(dev));
	memset(&dev5,0,sizeof(dev5));

	if(spmi_test_fixture_init(&fixture)){
		check(false,"build the SPMI probe fixture");
		return;
	}
	r=spmi_test_fixture_add_pmic(&fixture,4,"qcom,pm8916-regulators",
		&dev,&regs);
	check(r==0,"add the PM8916 SPMI PMIC node");
	if(r)return;
	r=spmi_test_fixture_add_rail(&fixture,regs,"s1","pm4-s1",true);
	if(!r)r=spmi_test_fixture_add_rail(&fixture,regs,"l1","pm4-l1",true);
	if(!r)r=spmi_test_fixture_add_rail(&fixture,regs,"l3","pm4-l3",true);
	if(!r)r=spmi_test_fixture_add_rail(&fixture,regs,"l2","pm4-l2",false);
	check(r==0,"add enabled and disabled SPMI rails");
	check(qcom_spmi_regulator_core_probe(&dev)==EPROBE_DEFER,
		"probe defers while the SPMI controller is absent");
	if(spmi_test_fixture_controller(&fixture,&fake)){
		check(false,"register the fake SPMI controller");
		goto out;
	}
	spmi_test_ctrl_version(&fake,4,0x1400,0,SPMI_REGULATOR_TYPE_BUCK,
		SPMI_REGULATOR_SUBTYPE_GP_CTL);
	spmi_test_ctrl_version(&fake,4,0x4000,0,SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_P150);
	spmi_test_ctrl_version(&fake,4,0x4200,0,SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_N600);
	r=qcom_spmi_regulator_core_probe(&dev);
	check(r==0,"probe the PM8916 SPMI regulators");
	if(r)goto out;
	data=dev.data;
	check(data->count==3,"register only enabled and supported rails");
	vreg=spmi_test_rail(data,"s1");
	check(vreg&&vreg->spmi.sid==4,"the peripheral client uses the PMIC slave id");
	check(vreg&&vreg->base==0x1400&&
	      vreg->logical_type==SPMI_REGULATOR_LOGICAL_TYPE_SMPS&&
	      vreg->n_voltages==159&&vreg->desc.ops,
		"PM8916 s1 is a SMPS rail");
	check(!spmi_test_rail(data,"l2"),"a disabled rail is skipped");
	check(!spmi_test_rail(data,"s2"),"an absent rail is skipped");
	if(!vreg)goto out;

	spmi_test_ctrl_set(&fake,4,0x1400+SPMI_COMMON_REG_ENABLE,0x01);
	check(vreg->desc.ops->enable(vreg->rdev)==0,
		"enable a SPMI regulator");
	value=spmi_test_ctrl_get(&fake,4,0x1400+SPMI_COMMON_REG_ENABLE);
	check(value==0x81,"enable sets the mask and preserves other bits");
	check(vreg->desc.ops->is_enabled(vreg->rdev)==1,
		"read back the enabled state");
	check(vreg->desc.ops->disable(vreg->rdev)==0,
		"disable a SPMI regulator");
	value=spmi_test_ctrl_get(&fake,4,0x1400+SPMI_COMMON_REG_ENABLE);
	check(value==0x01,"disable clears the mask and preserves other bits");
	check(vreg->desc.ops->is_enabled(vreg->rdev)==0,
		"read back the disabled state");

	spmi_test_ctrl_set(&fake,4,0x1400+SPMI_COMMON_REG_MODE,0x10);
	check(vreg->desc.ops->set_mode(vreg->rdev,REGULATOR_MODE_NORMAL)==0,
		"set the SMPS high power mode");
	value=spmi_test_ctrl_get(&fake,4,0x1400+SPMI_COMMON_REG_MODE);
	check(value==0x90,"mode update preserves unrelated control bits");
	check(vreg->desc.ops->get_mode(vreg->rdev)==REGULATOR_MODE_NORMAL,
		"read back the SMPS mode");
	check(vreg->desc.ops->set_mode(vreg->rdev,REGULATOR_MODE_FAST)==0&&
	      vreg->desc.ops->get_mode(vreg->rdev)==REGULATOR_MODE_FAST,
		"set and read the SMPS auto mode");
	check(vreg->desc.ops->set_load(vreg->rdev,50000)==0&&
	      vreg->desc.ops->get_mode(vreg->rdev)==REGULATOR_MODE_IDLE,
		"a low load vote selects idle mode");
	check(vreg->desc.ops->set_load(vreg->rdev,150000)==0&&
	      vreg->desc.ops->get_mode(vreg->rdev)==REGULATOR_MODE_NORMAL,
		"a high load vote selects normal mode");

	check(vreg->desc.ops->set_voltage_sel(vreg->rdev,0)==0&&
	      spmi_test_ctrl_get(&fake,4,0x1440)==0&&
	      spmi_test_ctrl_get(&fake,4,0x1441)==0,
		"write the first SMPS voltage selector");
	check(vreg->desc.ops->set_voltage_sel(vreg->rdev,96)==0&&
	      spmi_test_ctrl_get(&fake,4,0x1440)==1&&
	      spmi_test_ctrl_get(&fake,4,0x1441)==1,
		"write the second SMPS range and skip its hardware hole");
	check(vreg->desc.ops->get_voltage_sel(vreg->rdev)==96,
		"read back the SMPS selector");
	check(vreg->desc.ops->list_voltage(vreg->rdev,96)==1575000,
		"list the SMPS voltage");

	vreg=spmi_test_rail(data,"l1");
	check(vreg&&vreg->n_voltages==163,"PM8916 l1 uses the PLDO table");
	if(vreg){
		spmi_test_ctrl_set(&fake,4,0x4040,2);
		spmi_test_ctrl_set(&fake,4,0x4041,0);
		check(vreg->desc.ops->set_voltage_sel(vreg->rdev,0)==0&&
		      spmi_test_ctrl_get(&fake,4,0x4040)==2&&
		      spmi_test_ctrl_get(&fake,4,0x4041)==0,
			"write the first PLDO voltage selector");
		check(vreg->desc.ops->get_voltage_sel(vreg->rdev)==0&&
		      vreg->desc.ops->list_voltage(vreg->rdev,0)==750000,
			"read back the PLDO selector and voltage");
		check(vreg->desc.ops->set_bypass(vreg->rdev,true)==0&&
		      vreg->desc.ops->get_bypass(vreg->rdev,&bypass)==0&&bypass,
			"enable and read PLDO bypass");
		check(vreg->desc.ops->set_bypass(vreg->rdev,false)==0&&
		      vreg->desc.ops->get_bypass(vreg->rdev,&bypass)==0&&!bypass,
			"disable and read PLDO bypass");
	}
	vreg=spmi_test_rail(data,"l3");
	check(vreg&&vreg->n_voltages==126,"PM8916 l3 uses the NLDO2 table");
	if(vreg){
		spmi_test_ctrl_set(&fake,4,0x4240,1);
		spmi_test_ctrl_set(&fake,4,0x4241,0);
		check(vreg->desc.ops->set_voltage_sel(vreg->rdev,64)==0&&
		      spmi_test_ctrl_get(&fake,4,0x4240)==2&&
		      spmi_test_ctrl_get(&fake,4,0x4241)==2,
			"write the NLDO2 range 2 selector");
		check(vreg->desc.ops->get_voltage_sel(vreg->rdev)==64&&
		      vreg->desc.ops->list_voltage(vreg->rdev,64)==775000,
			"read back the NLDO2 selector and voltage");
	}

	consumer=regulator_get(NULL,"pm4-s1");
	vreg=spmi_test_rail(data,"s1");
	check(consumer&&vreg,"get the SMPS rail as a consumer");
	if(consumer&&vreg){
		int uV=regulator_list_voltage(consumer,1);

		fake.fail_write=true;
		check(regulator_enable(consumer)==EIO,
			"a failed enable write is a positive errno");
		check(regulator_set_voltage(consumer,uV,uV)==EIO,
			"a failed voltage write is a positive errno");
		check(vreg->desc.ops->set_mode(vreg->rdev,REGULATOR_MODE_NORMAL)==EIO&&
		      vreg->desc.ops->set_load(vreg->rdev,150000)==EIO,
			"failed mode writes are positive errnos");
		fake.fail_write=false;
		check(regulator_enable(consumer)==0&&
		      regulator_set_voltage(consumer,uV,uV)==0,
			"the consumer requests work once the bus does");
		fake.fail_write=true;
		check(regulator_disable(consumer)==EIO,
			"a failed disable write is a positive errno");
		fake.fail_write=false;
		check(regulator_disable(consumer)==0,"disable the consumer rail");
	}
	if(consumer)regulator_put(consumer);
	vreg=spmi_test_rail(data,"l1");
	if(vreg){
		fake.fail_read=true;
		check(vreg->desc.ops->get_bypass(vreg->rdev,&bypass)==EIO&&
		      vreg->desc.ops->set_voltage_sel(vreg->rdev,0)==EIO,
			"a failed read in an action is a positive errno");
		fake.fail_read=false;
		fake.fail_write=true;
		check(vreg->desc.ops->set_bypass(vreg->rdev,true)==EIO,
			"a failed bypass write is a positive errno");
		fake.fail_write=false;
	}

	r=spmi_test_fixture_add_pmic(&fixture,5,"qcom,pm8916-regulators",
		&dev5,&regs5);
	if(!r)r=spmi_test_fixture_add_rail(&fixture,regs5,"s1","pm5-s1",true);
	check(r==0,"add a second PMIC at another SPMI slave id");
	if(r)goto out;
	spmi_test_ctrl_version(&fake,5,0x1400,0,SPMI_REGULATOR_TYPE_BUCK,
		SPMI_REGULATOR_SUBTYPE_GP_CTL);
	check(qcom_spmi_regulator_core_probe(&dev5)==0&&
	      ((spmi_regulator_data*)dev5.data)->count==1,
		"probe the second PMIC");
	spmi_test_fixture_refresh(&fixture,&dev,"/spmi/pmic@4/regulators");
	vreg5=spmi_test_rail(dev5.data,"s1");
	check(vreg5&&vreg5->spmi.sid==5,"the second PMIC keeps its own slave id");
	vreg=spmi_test_rail(data,"s1");
	if(vreg5&&vreg){
		check(vreg->desc.ops->disable(vreg->rdev)==0,
			"leave the first PMIC rail disabled");
		check(vreg->desc.ops->set_voltage_sel(vreg->rdev,0)==0,
			"reset the first PMIC voltage selector");
		check(vreg5->desc.ops->enable(vreg5->rdev)==0,
			"enable the same rail name on the second PMIC");
		check(spmi_test_ctrl_get(&fake,5,
			0x1400+SPMI_COMMON_REG_ENABLE)==0x80&&
		      spmi_test_ctrl_get(&fake,4,
			0x1400+SPMI_COMMON_REG_ENABLE)==0x01,
			"the same register offset does not leak across slave ids");
		check(vreg5->desc.ops->set_voltage_sel(vreg5->rdev,96)==0&&
		      spmi_test_ctrl_get(&fake,5,0x1440)==1&&
		      spmi_test_ctrl_get(&fake,4,0x1440)==0,
			"voltage writes stay within one slave id");
		fake.fail_sid=4;
		check(vreg->desc.ops->enable(vreg->rdev)==EIO&&
		      vreg->desc.ops->is_enabled(vreg->rdev)==-EIO,
			"bus write and read failures are propagated");
		fake.fail_sid=-1;
	}
	check(qcom_spmi_regulator_core_remove(&dev5)==0&&
	      ((spmi_regulator_data*)dev5.data)->count==0,
		"remove the second PMIC rails");
	check(qcom_spmi_regulator_core_remove(&dev)==0&&
	      data->count==0,"remove the first PMIC rails");
	r=qcom_spmi_regulator_core_probe(&dev);
	check(r==0&&data->count==3,
		"re-probe after unregistering all rails");
	check(qcom_spmi_regulator_core_remove(&dev)==0,
		"remove the re-probed rails");
	check(qcom_spmi_regulator_core_remove(&dev)==0,
		"removing an empty regulator set is harmless");
out:
	if(dev5.data&&((spmi_regulator_data*)dev5.data)->count)
		qcom_spmi_regulator_core_remove(&dev5);
	if(dev.data&&((spmi_regulator_data*)dev.data)->count)
		qcom_spmi_regulator_core_remove(&dev);
	spmi_test_fixture_destroy(&fixture);
}

static void spmi_test_probe_pm660(void){
	static spmi_test_fixture fixture;
	static struct spmi_test_ctrl fake;
	device dev,dev2,dev3,dev4;
	spmi_regulator_data*data;
	struct spmi_regulator*vreg;
	int regs,regs2,regs3,regs4,r;
	memset(&dev,0,sizeof(dev));
	memset(&dev2,0,sizeof(dev2));
	memset(&dev3,0,sizeof(dev3));
	memset(&dev4,0,sizeof(dev4));

	if(spmi_test_fixture_init(&fixture)){
		check(false,"build the PM660 fixture");
		return;
	}
	r=spmi_test_fixture_add_pmic(&fixture,9,"qcom,pm660-regulators",
		&dev,&regs);
	if(!r)r=spmi_test_fixture_add_rail(&fixture,regs,"s1","pm660-s1",true);
	if(!r)r=spmi_test_fixture_add_rail(&fixture,regs,"l1","pm660-l1",true);
	if(!r)r=fdt_setprop_u32(fixture.tree,
		of_path_offset(fixture.tree,"/spmi/pmic@9/regulators/s1"),
		"qcom,pin-ctrl-enable",0x01);
	if(!r)r=fdt_setprop_u32(fixture.tree,
		of_path_offset(fixture.tree,"/spmi/pmic@9/regulators/s1"),
		"qcom,pin-ctrl-hpm",0x02);
	if(!r)r=fdt_setprop(fixture.tree,
		of_path_offset(fixture.tree,"/spmi/pmic@9/regulators/s1"),
		"regulator-pull-down",NULL,0);
	if(!r)r=fdt_setprop(fixture.tree,
		of_path_offset(fixture.tree,"/spmi/pmic@9/regulators/s1"),
		"regulator-soft-start",NULL,0);
	check(r==0,"add a configured PM660 rail");
	if(r)goto out;
	if(spmi_test_fixture_controller(&fixture,&fake)){
		check(false,"register the PM660 SPMI controller");
		goto out;
	}
	spmi_test_ctrl_version(&fake,9,0x1400,0,SPMI_REGULATOR_TYPE_BUCK,
		SPMI_REGULATOR_SUBTYPE_GP_CTL);
	spmi_test_ctrl_version(&fake,9,0x4000,0,SPMI_REGULATOR_TYPE_LDO,
		SPMI_REGULATOR_SUBTYPE_L660_N600_ST);
	r=qcom_spmi_regulator_core_probe(&dev);
	check(r==0,"probe the PM660 SPMI rails");
	if(r)goto out;
	data=dev.data;
	check(data->count==2,"register the configured PM660 rails");
	vreg=spmi_test_rail(data,"s1");
	check(vreg&&vreg->logical_type==SPMI_REGULATOR_LOGICAL_TYPE_SMPS&&
	      vreg->n_voltages==159&&vreg->slew_rate>0,
		"PM660 s1 uses the SMPS range and slew rate");
	if(vreg){
		check(spmi_test_ctrl_get(&fake,9,
			0x1400+SPMI_COMMON_REG_ENABLE)==0x01&&
		      spmi_test_ctrl_get(&fake,9,
			0x1400+SPMI_COMMON_REG_MODE)==0x02,
			"PM660 pin control is applied from device tree");
		check(spmi_test_ctrl_get(&fake,9,
			0x1400+SPMI_COMMON_REG_PULL_DOWN)==0x80,
			"PM660 generic pull-down is applied");
		check(vreg->desc.ops->list_voltage(vreg->rdev,158)==3125000,
			"PM660 SMPS range uses its 25 mV set points");
	}
	vreg=spmi_test_rail(data,"l1");
	check(vreg&&
	      vreg->logical_type==SPMI_REGULATOR_LOGICAL_TYPE_FTSMPS426&&
	      vreg->n_voltages==124&&vreg->slew_rate>0,
		"PM660 l1 uses the L660 range and slew rate");
	if(vreg)
		check(vreg->desc.ops->list_voltage(vreg->rdev,123)==1304000,
			"PM660 L660 range uses its 8 mV set points");
	check(qcom_spmi_regulator_core_remove(&dev)==0&&
	      data->count==0,"remove the PM660 SPMI rails");
	spmi_test_fixture_destroy(&fixture);
	memset(&fixture,0,sizeof(fixture));
	memset(&dev,0,sizeof(dev));

	if(spmi_test_fixture_init(&fixture)){
		check(false,"rebuild the PM660L fixture");
		return;
	}
	r=spmi_test_fixture_add_pmic(&fixture,10,"qcom,pm660l-regulators",
		&dev2,&regs2);
	if(!r)r=spmi_test_fixture_add_rail(&fixture,regs2,"s1",
		"pm660l-s1",true);
	if(!r)r=fdt_setprop_u32(fixture.tree,
		of_path_offset(fixture.tree,"/spmi/pmic@10/regulators/s1"),
		"qcom,pin-ctrl-enable",0x40);
	check(r==0,"add a PM660L rail with an invalid property");
	if(!r&&!spmi_test_fixture_controller(&fixture,&fake)){
		spmi_test_ctrl_version(&fake,10,0x1400,0,
			SPMI_REGULATOR_TYPE_BUCK,SPMI_REGULATOR_SUBTYPE_GP_CTL);
		r=qcom_spmi_regulator_core_probe(&dev2);
		check(r==EINVAL&&((spmi_regulator_data*)dev2.data)->count==0,
			"an invalid PM660L property rolls the probe back");
	}else check(false,"register the PM660L controller");
	spmi_test_fixture_destroy(&fixture);
	memset(&fixture,0,sizeof(fixture));
	memset(&dev3,0,sizeof(dev3));
	memset(&dev4,0,sizeof(dev4));

	if(spmi_test_fixture_init(&fixture)){
		check(false,"rebuild the duplicate rail fixture");
		return;
	}
	r=spmi_test_fixture_add_pmic(&fixture,11,"qcom,pm8916-regulators",
		&dev3,&regs3);
	if(!r)r=spmi_test_fixture_add_rail(&fixture,regs3,"s1",
		"shared-s1",true);
	if(!r)r=spmi_test_fixture_add_pmic(&fixture,12,
		"qcom,pm8916-regulators",&dev4,&regs4);
	if(!r)r=spmi_test_fixture_add_rail(&fixture,regs4,"s1",
		"shared-s1",true);
	check(r==0,"add two providers for one regulator name");
	if(!r&&!spmi_test_fixture_controller(&fixture,&fake)){
		spmi_test_ctrl_version(&fake,11,0x1400,0,
			SPMI_REGULATOR_TYPE_BUCK,SPMI_REGULATOR_SUBTYPE_GP_CTL);
		spmi_test_ctrl_version(&fake,12,0x1400,0,
			SPMI_REGULATOR_TYPE_BUCK,SPMI_REGULATOR_SUBTYPE_GP_CTL);
		check(qcom_spmi_regulator_core_probe(&dev3)==0,
			"probe the first provider of a shared rail name");
		check(qcom_spmi_regulator_core_probe(&dev4)==EEXIST&&
		      ((spmi_regulator_data*)dev4.data)->count==0,
			"a second provider cannot claim the same rail");
		check(qcom_spmi_regulator_core_remove(&dev3)==0,
			"remove the first shared rail provider");
	}else check(false,"register the duplicate rail controller");
out:
	if(dev4.data&&((spmi_regulator_data*)dev4.data)->count)
		qcom_spmi_regulator_core_remove(&dev4);
	if(dev3.data&&((spmi_regulator_data*)dev3.data)->count)
		qcom_spmi_regulator_core_remove(&dev3);
	if(dev2.data&&((spmi_regulator_data*)dev2.data)->count)
		qcom_spmi_regulator_core_remove(&dev2);
	if(dev.data&&((spmi_regulator_data*)dev.data)->count)
		qcom_spmi_regulator_core_remove(&dev);
	spmi_test_fixture_destroy(&fixture);
}

static void spmi_test_probe_policies(void){
	static spmi_test_fixture fixture;
	static struct spmi_test_ctrl fake;
	device dev;
	spmi_regulator_data*data;
	int regs,r;
	memset(&dev,0,sizeof(dev));

	if(spmi_test_fixture_init(&fixture)){
		check(false,"build the SPMI policy fixture");
		return;
	}
	r=spmi_test_fixture_add_pmic(&fixture,6,"qcom,pm8916-regulators",
		&dev,&regs);
	if(!r)r=spmi_test_fixture_add_rail(&fixture,regs,"s1","pm6-s1",true);
	if(!r)r=spmi_test_fixture_add_rail(&fixture,regs,"bogus",
		"pm6-bogus",true);
	check(r==0,"add a valid rail followed by an unknown rail");
	if(!r&&!spmi_test_fixture_controller(&fixture,&fake)){
		spmi_test_ctrl_version(&fake,6,0x1400,0,
			SPMI_REGULATOR_TYPE_BUCK,SPMI_REGULATOR_SUBTYPE_GP_CTL);
		r=qcom_spmi_regulator_core_probe(&dev);
		data=dev.data;
		check(r==EINVAL,"an unknown SPMI rail rejects the probe");
		check(data->count==0&&!data->rails[0],
			"a failed probe rolls back already registered rails");
	}else check(false,"register the policy fixture controller");
	spmi_test_fixture_destroy(&fixture);
	memset(&dev,0,sizeof(dev));

	if(spmi_test_fixture_init(&fixture)){
		check(false,"rebuild the SPMI policy fixture");
		return;
	}
	r=spmi_test_fixture_add_pmic(&fixture,7,"qcom,pm8916-regulators",
		&dev,&regs);
	if(!r)r=spmi_test_fixture_add_rail(&fixture,regs,"s1","pm7-s1",false);
	check(r==0,"add only a disabled rail");
	if(!r&&!spmi_test_fixture_controller(&fixture,&fake)){
		spmi_test_ctrl_version(&fake,7,0x1400,0,
			SPMI_REGULATOR_TYPE_BUCK,SPMI_REGULATOR_SUBTYPE_GP_CTL);
		check(qcom_spmi_regulator_core_probe(&dev)==ENODEV,
			"a provider with no enabled rails does not probe");
	}else check(false,"register the disabled-rail controller");
	spmi_test_fixture_destroy(&fixture);
	memset(&dev,0,sizeof(dev));

	if(spmi_test_fixture_init(&fixture)){
		check(false,"rebuild the SPMI policy fixture");
		return;
	}
	r=spmi_test_fixture_add_pmic(&fixture,8,"qcom,pm8916-regulators",
		&dev,&regs);
	if(!r)r=spmi_test_fixture_add_rail(&fixture,regs,"s1","pm8-s1",true);
	if(!r)r=spmi_test_fixture_add_rail(&fixture,regs,"l3","pm8-l3",true);
	check(r==0,"add a supported and an unsupported rail");
	if(!r&&!spmi_test_fixture_controller(&fixture,&fake)){
		spmi_test_ctrl_version(&fake,8,0x1400,0,
			SPMI_REGULATOR_TYPE_BUCK,SPMI_REGULATOR_SUBTYPE_GP_CTL);
		spmi_test_ctrl_version(&fake,8,0x4200,0,
			SPMI_REGULATOR_TYPE_LDO,0x7e);
		r=qcom_spmi_regulator_core_probe(&dev);
		data=dev.data;
		check(r==0&&data->count==1,
			"an unsupported hardware type is not bound as a regulator");
		check(!spmi_test_rail(data,"l3"),
			"the unsupported rail is absent from the registry");
		check(qcom_spmi_regulator_core_remove(&dev)==0,
			"remove the partially supported provider");
	}else check(false,"register the unsupported-rail controller");
	spmi_test_fixture_destroy(&fixture);
	memset(&dev,0,sizeof(dev));

	if(spmi_test_fixture_init(&fixture)){
		check(false,"rebuild the mixed ownership fixture");
		return;
	}
	r=spmi_test_fixture_add_pmic(&fixture,8,"qcom,pm8916-regulators",&dev,&regs);
	if(!r)r=spmi_test_fixture_add_rail(&fixture,regs,"s1","owned-s1",true);
	if(!r)r=spmi_test_fixture_add_rail(&fixture,regs,"l3","foreign-l3",true);
	check(!r,"add owned and foreign rails below one addressless provider");
	if(!r&&!spmi_test_fixture_controller(&fixture,&fake)){
		fake.unowned_base=0x4200;
		spmi_test_ctrl_version(&fake,8,0x1400,0,
			SPMI_REGULATOR_TYPE_BUCK,SPMI_REGULATOR_SUBTYPE_GP_CTL);
		spmi_test_ctrl_version(&fake,8,0x4200,0,
			SPMI_REGULATOR_TYPE_LDO,SPMI_REGULATOR_SUBTYPE_N600);
		r=qcom_spmi_regulator_core_probe(&dev);
		data=dev.data;
		check(!r&&data->count==1&&spmi_test_rail(data,"s1"),
			"keep the owned rail when a sibling belongs to another EE");
		check(!spmi_test_rail(data,"l3")&&!fake.unowned_reads,
			"reject the foreign rail before any register access");
		check(!qcom_spmi_regulator_core_remove(&dev),"remove the owned rail provider");
	}else check(false,"register the mixed ownership controller");
	spmi_test_fixture_destroy(&fixture);
}

static int qcom_spmi_regulator_selftest(void){
	spmi_test_tables();
	spmi_test_match();
	spmi_test_ranges();
	spmi_test_map();
	spmi_test_slew();
	spmi_test_ramp();
	spmi_test_config();
	spmi_test_driver_tables();
	spmi_test_probe_ops();
	spmi_test_probe_pm660();
	spmi_test_probe_policies();
	log_info("Qualcomm SPMI regulator self test: %u passed, %u failed",
		spmi_test_passed,spmi_test_failed);
	return spmi_test_failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_spmi_regulator,"qcom-spmi-regulator",
	"Qualcomm SPMI regulator type, revision and voltage range mapping",
	qcom_spmi_regulator_selftest,SELFTEST_DEFAULT);
