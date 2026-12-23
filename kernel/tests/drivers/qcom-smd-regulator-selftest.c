// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-smd-regulator-test"

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/power/regulator.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/power/regulator/qcom/qcom-smd-regulator/smd-regulator.h"
#include"../../drivers/power/regulator/qcom/qcom-smd-regulator/downstream.h"
#include"../../drivers/power/regulator/core/regulator-private.h"
#include"../../drivers/soc/qcom/smd-rpm/smd-rpm.h"
#include"qcom-smd-rpm-fake.h"

#define SMD_TEST_TREE_SIZE 8192U
#define SMD_TEST_TIMEOUT_MS 100U
#define SMD_TEST_RPM_COUNT 2U

typedef struct smd_test_fixture{
	uint8_t storage[SMD_TEST_TREE_SIZE];
	fdt tree;
	int provider_node;
	device provider_dev;
	device consumer_dev;
	device supply_dev;
	const of_match*match;
	regulator_desc supply_desc;
	regulator_dev*supply_rdev;
	unsigned int rpm_index;
	bool probed;
}smd_test_fixture;

typedef struct smd_test_supply_state{
	bool enabled;
}smd_test_supply_state;

static unsigned int smd_test_passed;
static unsigned int smd_test_failed;
static qcom_smd_rpm_fake smd_test_rpm[SMD_TEST_RPM_COUNT];
static smd_test_fixture smd_test_fixture_a;
static smd_test_fixture smd_test_fixture_b;
static smd_test_supply_state smd_test_supply;

#define check(condition,what) do{ \
	if(condition)smd_test_passed++; \
	else{ \
		smd_test_failed++; \
		log_error("FAIL: %s",what); \
	} \
}while(0)

extern driver qcom_smd_regulator_driver;

static uint32_t smd_test_le32(const uint8_t*data){
	uint32_t value;
	memcpy(&value,data,sizeof(value));
#if __BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	value=__builtin_bswap32(value);
#endif
	return value;
}

static const of_match*smd_test_match(const char*compatible){
	for(const of_match*match=qcom_smd_regulator_driver.of;
	    match&&match->compatible;match++)
		if(!strcmp(match->compatible,compatible))return match;
	return NULL;
}

static const struct smd_regulator_hw*smd_test_hw(
	const struct smd_regulator_table*table,const char*name
){
	for(size_t i=0;table&&i<table->num_rails;i++)
		if(!strcmp(table->rails[i].name,name))return &table->rails[i];
	return NULL;
}

static bool smd_test_range(const struct smd_regulator_hw*hw,unsigned index,
	uint32_t min_uV,uint16_t first,uint16_t last,uint32_t step_uV
){
	const struct smd_regulator_range*range;
	if(!hw||index>=hw->num_ranges)return false;
	range=&hw->ranges[index];
	return range->min_uV==min_uV&&range->min_sel==first&&
		range->max_sel==last&&range->step_uV==step_uV;
}

static void smd_test_tables(void){
	static const char*const names[]={
		"s1","s2","s3","s4","l1","l2","l3","l4","l5","l6","l7",
		"l8","l9","l10","l11","l12","l13","l14","l15","l16","l17","l18",
	};
	const of_match*match=smd_test_match("qcom,rpm-pm8916-regulators");
	const struct smd_regulator_table*table=match?match->data:NULL;
	const struct smd_regulator_hw*hw;

	check(match&&table,"match the PM8916 RPM-SMD regulator table");
	check(table&&table->num_rails==ARRAY_SIZE(names),
		"PM8916 exposes 22 RPM-SMD regulator entries");
	if(!table||table->num_rails!=ARRAY_SIZE(names))return;
	for(size_t i=0;i<ARRAY_SIZE(names);i++)
		check(!strcmp(table->rails[i].name,names[i]),
			"PM8916 table keeps the expected rail order");
	hw=smd_test_hw(table,"s1");
	check(hw&&hw->resource_type==SMD_REG_RESOURCE_SMPA&&
	      hw->resource_id==1&&hw->n_voltages==128&&
	      !strcmp(hw->supply,"vdd_s1"),
		"s1 is SMPA 1 with 128 buck selectors");
	check(hw&&smd_test_range(hw,0,375000,0,95,12500)&&
	      smd_test_range(hw,1,750000,96,127,25000),
		"s1 keeps both buck voltage ranges");
	hw=smd_test_hw(table,"s4");
	check(hw&&hw->resource_type==SMD_REG_RESOURCE_SMPA&&
	      hw->resource_id==4&&hw->n_voltages==32&&
	      smd_test_range(hw,0,1550000,0,31,25000),
		"s4 is the high-voltage SMPS range");
	hw=smd_test_hw(table,"l1");
	check(hw&&hw->resource_type==SMD_REG_RESOURCE_LDOA&&
	      hw->resource_id==1&&hw->n_voltages==94&&
	      !strcmp(hw->supply,"vdd_l1_l2_l3")&&
	      smd_test_range(hw,0,375000,0,93,12500),
		"l1 is the low-voltage NLDO range");
	hw=smd_test_hw(table,"l18");
	check(hw&&hw->resource_type==SMD_REG_RESOURCE_LDOA&&
	      hw->resource_id==18&&hw->n_voltages==128&&
	      !strcmp(hw->supply,
		"vdd_l8_l9_l10_l11_l12_l13_l14_l15_l16_l17_l18")&&
	      smd_test_range(hw,0,1750000,0,127,12500),
		"l18 is the PLDO range with its shared supply");
	check(!smd_test_match("qcom,pm8998-rpmh-regulators")&&
	      !smd_test_match("qcom,rpm-pm8005-regulators"),
		"do not claim RPMh or unrelated PMIC regulator bindings");

	match=smd_test_match("qcom,rpm-pm8998-regulators");
	table=match?match->data:NULL;
	check(match&&table&&table->num_rails==43,
		"PM8998 exposes 13 SMPS, 28 LDO and two switch rails");
	if(table&&table->num_rails==43){
		check(!strcmp(table->rails[0].name,"s1")&&
		      !strcmp(table->rails[12].name,"s13")&&
		      !strcmp(table->rails[13].name,"l1")&&
		      !strcmp(table->rails[40].name,"l28")&&
		      !strcmp(table->rails[41].name,"lvs1")&&
		      !strcmp(table->rails[42].name,"lvs2"),
			"PM8998 keeps the mainline rail order");
		hw=smd_test_hw(table,"s1");
		check(hw&&hw->kind==SMD_REG_KIND_VOLTAGE&&
		      hw->resource_type==SMD_REG_RESOURCE_SMPA&&
		      hw->resource_id==1&&hw->n_voltages==259&&
		      smd_test_range(hw,0,320000,0,258,4000),
			"s1 is the PM8998 fast SMPS range");
		hw=smd_test_hw(table,"s3");
		check(hw&&hw->n_voltages==216&&
		      smd_test_range(hw,0,320000,0,215,8000),
			"s3 is the PM8998 high-current SMPS range");
		hw=smd_test_hw(table,"l1");
		check(hw&&hw->resource_type==SMD_REG_RESOURCE_LDOA&&
		      hw->resource_id==1&&hw->n_voltages==128&&
		      !strcmp(hw->supply,"vdd_l1_l27")&&
		      smd_test_range(hw,0,312000,0,127,8000),
			"l1 is the PM8998 NLDO range");
		hw=smd_test_hw(table,"l6");
		check(hw&&hw->n_voltages==256&&
		      smd_test_range(hw,0,1664000,0,255,8000),
			"l6 is the PM8998 PLDO range");
		hw=smd_test_hw(table,"l7");
		check(hw&&hw->n_voltages==128&&
		      smd_test_range(hw,0,1256000,0,127,8000),
			"l7 is the PM8998 low-voltage PLDO range");
		hw=smd_test_hw(table,"lvs1");
		check(hw&&hw->kind==SMD_REG_KIND_SWITCH&&
		      hw->resource_type==SMD_REG_RESOURCE_VSA&&
		      hw->resource_id==1&&!hw->n_voltages&&
		      !strcmp(hw->supply,"vdd_lvs1_lvs2"),
			"lvs1 is a VSA switch with no voltage selector");
	}

	match=smd_test_match("qcom,rpm-pmi8998-regulators");
	table=match?match->data:NULL;
	check(match&&table&&table->num_rails==1,
		"PMI8998 exposes its single BOB rail");
	hw=table&&table->num_rails==1?&table->rails[0]:NULL;
	check(hw&&hw->kind==SMD_REG_KIND_BOB&&
	      hw->resource_type==SMD_REG_RESOURCE_BOBB&&
	      hw->resource_id==1&&hw->n_voltages==84&&
	      !strcmp(hw->supply,"vdd_bob")&&
	      smd_test_range(hw,0,1824000,0,83,32000),
		"the PMI8998 BOB keeps its BOBB range");

	match=smd_test_match("qcom,rpm-pm660-regulators");
	table=match?match->data:NULL;
	check(match&&table&&table->num_rails==24,
		"PM660 exposes six SMPS and 18 LDO rails");
	if(table&&table->num_rails==24){
		hw=smd_test_hw(table,"s1");
		check(hw&&hw->resource_type==SMD_REG_RESOURCE_SMPA&&
		      hw->resource_id==1&&hw->n_voltages==200&&
		      !strcmp(hw->supply,"vdd_s1")&&
		      smd_test_range(hw,0,355000,0,199,5000),
			"s1 is the PM660 fast SMPS range");
		hw=smd_test_hw(table,"s4");
		check(hw&&hw->resource_type==SMD_REG_RESOURCE_SMPA&&
		      hw->resource_id==4&&hw->n_voltages==217&&
		      smd_test_range(hw,0,320000,0,216,8000),
			"s4 is the PM660 high-current SMPS range");
		hw=smd_test_hw(table,"l1");
		check(hw&&hw->resource_type==SMD_REG_RESOURCE_LDOA&&
		      hw->resource_id==1&&hw->n_voltages==124&&
		      !strcmp(hw->supply,"vdd_l1_l6_l7")&&
		      smd_test_range(hw,0,320000,0,123,8000),
			"l1 is the PM660 NLDO660 range");
		hw=smd_test_hw(table,"l2");
		check(hw&&hw->n_voltages==125&&
		      !strcmp(hw->supply,"vdd_l2_l3")&&
		      smd_test_range(hw,0,312000,0,124,8000),
			"l2 is the PM660 HT NLDO range");
		hw=smd_test_hw(table,"l8");
		check(hw&&hw->n_voltages==63&&
		      !strcmp(hw->supply,"vdd_l8_l9_l10_l11_l12_l13_l14")&&
		      smd_test_range(hw,0,1504000,0,62,8000),
			"l8 is the PM660 HT low-voltage PLDO range");
		hw=smd_test_hw(table,"l15");
		check(hw&&hw->n_voltages==256&&
		      !strcmp(hw->supply,"vdd_l15_l16_l17_l18_l19")&&
		      smd_test_range(hw,0,1504000,0,255,8000),
			"l15 is the PM660 PLDO660 range");
		check(!smd_test_hw(table,"l4"),
			"PM660 does not expose the inaccessible l4 rail");
	}

	match=smd_test_match("qcom,rpm-pm660l-regulators");
	table=match?match->data:NULL;
	check(match&&table&&table->num_rails==15,
		"PM660L exposes three SMPS, eleven LDO and BOB rails");
	if(table&&table->num_rails==15){
		check(!strcmp(table->rails[0].name,"s1")&&
		      !strcmp(table->rails[2].name,"s3")&&
		      !strcmp(table->rails[3].name,"s5")&&
		      !strcmp(table->rails[4].name,"l1")&&
		      !strcmp(table->rails[14].name,"bob"),
			"PM660L keeps the mainline rail order");
		hw=smd_test_hw(table,"s1");
		check(hw&&hw->resource_type==SMD_REG_RESOURCE_SMPB&&
		      hw->resource_id==1&&hw->n_voltages==200,
			"PM660L s1 uses the SMPB resource");
		hw=smd_test_hw(table,"s3");
		check(hw&&hw->resource_type==SMD_REG_RESOURCE_RWCX&&
		      hw->resource_id==0&&hw->n_voltages==200&&
		      !strcmp(hw->supply,"vdd_s3_s4"),
			"PM660L s3 uses the RWCX resource");
		hw=smd_test_hw(table,"s5");
		check(hw&&hw->resource_type==SMD_REG_RESOURCE_RWMX&&
		      hw->resource_id==0&&hw->n_voltages==200&&
		      !strcmp(hw->supply,"vdd_s5"),
			"PM660L s5 uses the RWMX resource");
		hw=smd_test_hw(table,"l1");
		check(hw&&hw->resource_type==SMD_REG_RESOURCE_LDOB&&
		      hw->resource_id==1&&hw->n_voltages==124,
			"PM660L l1 is an LDOB NLDO660 rail");
		hw=smd_test_hw(table,"l9");
		check(hw&&hw->resource_type==SMD_REG_RESOURCE_RWLC&&
		      hw->resource_id==0&&hw->n_voltages==125,
			"PM660L l9 uses the RWLC resource");
		hw=smd_test_hw(table,"l10");
		check(hw&&hw->resource_type==SMD_REG_RESOURCE_RWLM&&
		      hw->resource_id==0&&hw->n_voltages==125,
			"PM660L l10 uses the RWLM resource");
		hw=smd_test_hw(table,"bob");
		check(hw&&hw->kind==SMD_REG_KIND_BOB&&
		      hw->resource_type==SMD_REG_RESOURCE_BOBB&&
		      hw->resource_id==1&&hw->n_voltages==85&&
		      !strcmp(hw->supply,"vdd_bob")&&
		      smd_test_range(hw,0,1800000,0,84,32000),
			"the PM660L BOB keeps its BOBB range");
	}
}

static int smd_test_add_size_cells(smd_test_fixture*fixture,int node){
	if(fdt_setprop_u32(fixture->tree,node,"#address-cells",1))return EINVAL;
	if(fdt_setprop_u32(fixture->tree,node,"#size-cells",1))return EINVAL;
	return 0;
}

static int smd_test_init_compatible(smd_test_fixture*,const char*);

static int smd_test_init(smd_test_fixture*fixture){
	return smd_test_init_compatible(fixture,"qcom,rpm-pm8916-regulators");
}

static int smd_test_init_compatible(
	smd_test_fixture*fixture,const char*compatible
){
	int root;
	memset(fixture,0,sizeof(*fixture));
	fixture->match=smd_test_match(compatible);
	if(!fixture->match||!fixture->match->data)return ENOENT;
	if(fdt_create_empty_tree(fixture->storage,
	   sizeof(fixture->storage))!=0)return ENOMEM;
	fixture->tree=fixture->storage;
	root=fdt_path_offset(fixture->tree,"/");
	if(root<0||smd_test_add_size_cells(fixture,root))return EINVAL;
	fixture->provider_node=fdt_add_subnode(fixture->tree,root,"regulators");
	if(fixture->provider_node<0)return -fixture->provider_node;
	if(fdt_setprop_string(fixture->tree,fixture->provider_node,"compatible",
	   fixture->match->compatible))return EINVAL;
	fixture->provider_dev=(device){
		.of={
			.match=(of_match*)fixture->match,
			.fdt=&fixture->tree,
			.node=fixture->provider_node,
		},
		.data=zalloc(qcom_smd_regulator_driver.data_size),
	};
	if(!fixture->provider_dev.data)return ENOMEM;
	return 0;
}

static int smd_test_add_rail(
	smd_test_fixture*fixture,const char*name,const char*regulator_name
){
	int parent=fdt_path_offset(fixture->tree,"/regulators");
	int node;

	if(parent<0)return -parent;
	fixture->provider_node=parent;
	node=fdt_add_subnode(fixture->tree,parent,name);
	if(node<0)return -node;
	if(regulator_name&&fdt_setprop_string(fixture->tree,node,
	   "regulator-name",regulator_name))return EINVAL;
	return 0;
}

static int smd_test_set_node_prop(smd_test_fixture*fixture,
	const char*path,const char*name,int value,bool empty
){
	int node=fdt_path_offset(fixture->tree,path);
	if(node<0)return -node;
	if(empty)return fdt_setprop(fixture->tree,node,name,NULL,0)?EINVAL:0;
	return fdt_setprop_u32(fixture->tree,node,name,(uint32_t)value)?EINVAL:0;
}

static int smd_test_supply_enable(regulator_dev*rdev){
	smd_test_supply_state*data=regulator_get_drvdata(rdev);
	if(!data)return EINVAL;
	data->enabled=true;
	return 0;
}

static int smd_test_supply_disable(regulator_dev*rdev){
	smd_test_supply_state*data=regulator_get_drvdata(rdev);
	if(!data)return EINVAL;
	data->enabled=false;
	return 0;
}

static int smd_test_supply_is_enabled(regulator_dev*rdev){
	smd_test_supply_state*data=regulator_get_drvdata(rdev);
	return data?data->enabled:EINVAL;
}

static const regulator_ops smd_test_supply_ops={
	.enable=smd_test_supply_enable,
	.disable=smd_test_supply_disable,
	.is_enabled=smd_test_supply_is_enabled,
};

static int smd_test_register_supply(smd_test_fixture*fixture){
	regulator_config config;
	int node=fdt_path_offset(fixture->tree,"/supply");

	if(node<0)return -node;
	smd_test_supply.enabled=false;
	fixture->supply_dev.of=(of_node){
		.fdt=&fixture->tree,
		.node=node,
	};
	fixture->supply_desc=(regulator_desc){
		.name="test-supply",
		.ops=&smd_test_supply_ops,
		.n_voltages=1,
		.fixed_uV=1800000,
	};
	memset(&config,0,sizeof(config));
	config.dev=&fixture->supply_dev;
	config.of_node=&fixture->supply_dev.of;
	config.driver_data=&smd_test_supply;
	if(!(fixture->supply_rdev=regulator_register(
	   &fixture->supply_desc,&config)))
		return errno?:EIO;
	return 0;
}

static int smd_test_add_supply(smd_test_fixture*fixture,bool register_supply){
	int root=fdt_path_offset(fixture->tree,"/");
	int supply;

	if(root<0)return -root;
	supply=fdt_add_subnode(fixture->tree,root,"supply");
	if(supply<0)return -supply;
	if(fdt_setprop_string(fixture->tree,supply,"regulator-name",
	   "test-supply"))return EINVAL;
	supply=fdt_path_offset(fixture->tree,"/supply");
	if(supply<0||fdt_setprop_u32(fixture->tree,supply,"phandle",10))
		return EINVAL;
	fixture->provider_node=fdt_path_offset(fixture->tree,"/regulators");
	if(fixture->provider_node<0)return -fixture->provider_node;
	if(fdt_setprop_u32(fixture->tree,fixture->provider_node,
	   "vdd_l1_l2_l3-supply",10))return EINVAL;
	return register_supply?smd_test_register_supply(fixture):0;
}

static int smd_test_attach_rpm(smd_test_fixture*fixture,unsigned int index){
	int r;
	if(index>=SMD_TEST_RPM_COUNT)return EINVAL;
	if((r=qcom_smd_rpm_fake_init(&smd_test_rpm[index],"smd-reg-rpm")))
		return r;
	qcom_smd_rpm_test_set_timeout(smd_test_rpm[index].rpm,
		SMD_TEST_TIMEOUT_MS);
	fixture->rpm_index=index;
	fixture->provider_dev.parent=&smd_test_rpm[index].provider;
	return 0;
}

static int smd_test_probe(smd_test_fixture*fixture){
	fixture->provider_node=fdt_path_offset(fixture->tree,"/regulators");
	if(fixture->provider_node<0)return -fixture->provider_node;
	fixture->provider_dev.of.node=fixture->provider_node;
	int r=qcom_smd_regulator_core_probe(&fixture->provider_dev);
	check(qcom_smd_rpm_test_claim_invariant(),"every probe or rollback keeps owned claims linked");
	if(!r)fixture->probed=true;
	return r;
}

static void smd_test_cleanup(smd_test_fixture*fixture,unsigned int index){
	if(fixture->probed){
		int r=qcom_smd_regulator_core_remove(&fixture->provider_dev);
		check(qcom_smd_rpm_test_claim_invariant(),"provider removal keeps the claim list consistent");
		if(r)log_error("remove RPM-SMD regulator provider failed: %s",
			strerror(r));
		fixture->probed=false;
	}
	if(fixture->supply_rdev){
		(void)regulator_unregister(fixture->supply_rdev);
		fixture->supply_rdev=NULL;
	}
	free(fixture->provider_dev.data);
	fixture->provider_dev.data=NULL;
	if(index<SMD_TEST_RPM_COUNT)
		qcom_smd_rpm_fake_cleanup(&smd_test_rpm[index]);
	check(qcom_smd_rpm_test_claim_invariant(),"transport destruction leaves no unlinked claim nodes");
	memset(fixture,0,sizeof(*fixture));
}

static const qcom_smd_rpm_fake_transfer*smd_test_transfer(
	smd_test_fixture*fixture,unsigned int index
){
	return qcom_smd_rpm_fake_get(&smd_test_rpm[fixture->rpm_index],index);
}

static bool smd_test_kvp(const qcom_smd_rpm_fake_transfer*transfer,
	unsigned int index,uint32_t key,uint32_t value){
	const uint8_t*data;
	if(!transfer||(index+1U)*12U>transfer->count)return false;
	data=transfer->data+index*12U;
	return smd_test_le32(data)==key&&smd_test_le32(data+4)==4&&
		smd_test_le32(data+8)==value;
}

static bool smd_test_switch(const qcom_smd_rpm_fake_transfer*transfer,
	uint32_t type,uint32_t id,bool enabled){
	return transfer&&transfer->state==QCOM_SMD_RPM_ACTIVE_STATE&&
		transfer->resource_type==type&&transfer->resource_id==id&&
		smd_test_kvp(transfer,0,SMD_REG_KEY_SWEN,
		enabled?1:0);
}

static void smd_test_behavior(void){
	smd_test_fixture*fixture=&smd_test_fixture_a;
	regulator *s1=NULL,*l1=NULL,*l4=NULL;
	const qcom_smd_rpm_fake_transfer*transfer;
	bool supply_was;
	int enable_l1,r;

	r=smd_test_init(fixture);
	check(r==0,"build the PM8916 regulator fixture");
	if(r)return;
	r=smd_test_add_supply(fixture,false);
	check(r==0,"describe the parent supply rail");
	if(!r)r=smd_test_add_rail(fixture,"s1","vdd-s1");
	if(!r)r=smd_test_add_rail(fixture,"l1","vdd-l1");
	if(!r)r=smd_test_add_rail(fixture,"l4","vdd-l4");
	check(r==0,"add enabled S1, L1 and L4 rails");
	if(!r)r=smd_test_add_rail(fixture,"l2","vdd-l2");
	if(!r){
		int node=fdt_path_offset(fixture->tree,"/regulators/l2");
		if(node<0||fdt_setprop_string(fixture->tree,node,"status",
		   "disabled"))r=EINVAL;
	}
	check(r==0,"add a disabled L2 child");
	if(!r)r=smd_test_register_supply(fixture);
	check(r==0,"register the parent supply rail");
	if(r){
		smd_test_cleanup(fixture,0);
		return;
	}
	r=smd_test_probe(fixture);
	check(r==EPROBE_DEFER,"defer the provider until RPM is available");
	r=smd_test_attach_rpm(fixture,0);
	check(r==0,"attach the RPM test transport");
	if(!r)r=smd_test_probe(fixture);
	check(r==0,"probe the PM8916 regulator provider");
	if(r){
		smd_test_cleanup(fixture,0);
		return;
	}
	s1=regulator_get(&fixture->consumer_dev,"vdd-s1");
	l1=regulator_get(&fixture->consumer_dev,"vdd-l1");
	l4=regulator_get(&fixture->consumer_dev,"vdd-l4");
	check(s1&&l1&&l4,"resolve the enabled regulator children");
	check(!regulator_get_optional(&fixture->consumer_dev,"vdd-l2"),
		"skip a disabled regulator child");
	if(!s1||!l1||!l4)goto out;

	check(regulator_count_voltages(s1)==128&&
	      regulator_list_voltage(s1,0)==375000&&
	      regulator_list_voltage(s1,95)==1562500&&
	      regulator_list_voltage(s1,96)==750000&&
	      regulator_list_voltage(s1,127)==1525000,
		"map both buck selector ranges to microvolts");
	check(regulator_list_voltage(l1,0)==375000&&
	      regulator_list_voltage(l1,93)==1537500&&
	      regulator_list_voltage(l4,0)==1750000&&
	      regulator_list_voltage(l4,127)==3337500,
		"map NLDO and PLDO selectors to microvolts");
	check(regulator_list_voltage(s1,128)==EINVAL&&
	      regulator_list_voltage(l1,94)==EINVAL,
		"reject selectors outside each rail range");

	check(qcom_smd_rpm_fake_count(&smd_test_rpm[0])==0&&
	      regulator_set_voltage(s1,1100000,1100000)==0&&
	      qcom_smd_rpm_fake_count(&smd_test_rpm[0])==0&&
	      regulator_get_voltage(s1)==1100000,
		"cache a disabled voltage without an RPM write");
	check(regulator_enable(s1)==0&&
	      qcom_smd_rpm_fake_count(&smd_test_rpm[0])==1,
		"enable sends the dirty switch and voltage keys");
	transfer=smd_test_transfer(fixture,0);
	check(smd_test_switch(transfer,SMD_REG_RESOURCE_SMPA,1,true)&&
	      transfer->count==24&&
	      smd_test_kvp(transfer,1,SMD_REG_KEY_UV,1100000),
		"pack the switch and voltage requests as little-endian KPIs");
	check(regulator_is_enabled(s1)==1,
		"report the enabled state cached by the driver");

	check(regulator_disable(s1)==0&&
	      smd_test_switch(smd_test_transfer(fixture,1),
		SMD_REG_RESOURCE_SMPA,1,false)&&
	      smd_test_transfer(fixture,1)->count==12,
		"disable sends only the dirty switch key");
	check(regulator_enable(s1)==0&&
	      smd_test_switch(smd_test_transfer(fixture,2),
		SMD_REG_RESOURCE_SMPA,1,true),
		"a successful ACK clears the dirty flags");

	qcom_smd_rpm_fake_set_error(&smd_test_rpm[0],EIO);
	check(regulator_set_voltage(s1,1200000,1200000)==EIO&&
	      regulator_get_voltage(s1)==1100000&&
	      qcom_smd_rpm_fake_count(&smd_test_rpm[0])==3,
		"a failed voltage write keeps the old visible voltage");
	qcom_smd_rpm_fake_set_error(&smd_test_rpm[0],0);
	check(regulator_set_voltage(s1,1200000,1200000)==0,
		"retry a failed voltage request");
	transfer=smd_test_transfer(fixture,3);
	check(transfer&&transfer->count==12&&
	      smd_test_kvp(transfer,0,SMD_REG_KEY_UV,1200000),
		"retry sends only the voltage key");

	qcom_smd_rpm_fake_set_error(&smd_test_rpm[0],ENODEV);
	check(regulator_disable(s1)==ENODEV&&regulator_is_enabled(s1)==1,
		"a failed disable keeps the rail enabled");
	qcom_smd_rpm_fake_set_error(&smd_test_rpm[0],0);
	check(regulator_disable(s1)==0&&regulator_is_enabled(s1)==0,
		"a retried disable reaches the RPM");

	check(regulator_set_voltage(s1,1050000,1050000)==0&&
	      qcom_smd_rpm_fake_count(&smd_test_rpm[0])==5&&
	      regulator_get_voltage(s1)==1050000,
		"cache a new voltage while the rail is disabled");
	qcom_smd_rpm_fake_set_error(&smd_test_rpm[0],EIO);
	check(regulator_enable(s1)==EIO&&regulator_is_enabled(s1)==0,
		"a failed enable leaves the rail disabled");
	qcom_smd_rpm_fake_set_error(&smd_test_rpm[0],0);
	check(regulator_enable(s1)==0&&regulator_is_enabled(s1)==1,
		"retry the enable with the cached voltage");
	transfer=smd_test_transfer(fixture,5);
	check(transfer&&transfer->count==24&&
	      smd_test_kvp(transfer,0,SMD_REG_KEY_SWEN,1)&&
	      smd_test_kvp(transfer,1,SMD_REG_KEY_UV,1050000),
		"the retried enable flushes both dirty keys");

	qcom_smd_rpm_fake_reset(&smd_test_rpm[0]);
	supply_was=smd_test_supply.enabled;
	enable_l1=regulator_enable(l1);
	check(!supply_was&&enable_l1==0&&
	      smd_test_supply.enabled&&
	      qcom_smd_rpm_fake_count(&smd_test_rpm[0])==1,
		"enabling a rail enables its supply first");
	check(regulator_disable(l1)==0&&!smd_test_supply.enabled,
		"disabling a rail releases its supply");
	check(regulator_disable(s1)==0,
		"return the last enabled rail to a disabled state");

out:
	if(s1)regulator_put(s1);
	if(l1)regulator_put(l1);
	if(l4)regulator_put(l4);
	smd_test_cleanup(fixture,0);
}

static void smd_test_autostart(void){
	smd_test_fixture*fixture=&smd_test_fixture_b;
	regulator *s1=NULL,*l4=NULL;
	int r,unowned_boot,enable_boot,disable_boot,disable_always;
	unsigned transfers;

	r=smd_test_init(fixture);
	check(r==0,"build the boot-on regulator fixture");
	if(!r)r=smd_test_add_rail(fixture,"s1","vdd-s1");
	if(!r)r=smd_test_add_rail(fixture,"l4","vdd-l4");
	if(!r)r=smd_test_set_node_prop(fixture,"/regulators/s1",
		"regulator-boot-on",0,true);
	if(!r)r=smd_test_set_node_prop(fixture,"/regulators/l4",
		"regulator-always-on",0,true);
	check(r==0,"describe boot-on and always-on constraints");
	if(!r)r=smd_test_attach_rpm(fixture,0);
	if(!r)r=smd_test_probe(fixture);
	check(r==0,"probe rails with boot-time constraints");
	if(r)goto out;
	check(qcom_smd_rpm_fake_count(&smd_test_rpm[0])==2,
		"boot-on and always-on rails enable at registration");
	check(smd_test_switch(smd_test_transfer(fixture,0),
		SMD_REG_RESOURCE_SMPA,1,true)||
	      smd_test_switch(smd_test_transfer(fixture,1),
		SMD_REG_RESOURCE_SMPA,1,true),
		"the boot-on rail enables S1");
	check(smd_test_switch(smd_test_transfer(fixture,0),
		SMD_REG_RESOURCE_LDOA,4,true)||
	      smd_test_switch(smd_test_transfer(fixture,1),
		SMD_REG_RESOURCE_LDOA,4,true),
		"the always-on rail enables L4");
	s1=regulator_get(&fixture->consumer_dev,"vdd-s1");
	l4=regulator_get(&fixture->consumer_dev,"vdd-l4");
	check(s1&&l4&&regulator_is_enabled(s1)==1&&
	      regulator_is_enabled(l4)==1,
		"both boot-time rails start enabled");
	if(!s1||!l4)goto out;
	unowned_boot=regulator_disable(s1);
	check(unowned_boot==EINVAL&&regulator_is_enabled(s1)==1&&
		qcom_smd_rpm_fake_count(&smd_test_rpm[0])==2,
		"a consumer cannot drop an unmatched boot-on reference");
	enable_boot=regulator_enable(s1);
	disable_boot=enable_boot?enable_boot:regulator_disable(s1);
	check(!enable_boot&&!disable_boot&&regulator_is_enabled(s1)==1&&
		qcom_smd_rpm_fake_count(&smd_test_rpm[0])==2,
		"a balanced consumer vote preserves the boot-on reference");
	disable_always=regulator_disable(l4);
	transfers=qcom_smd_rpm_fake_count(&smd_test_rpm[0]);
	if(disable_always!=EPERM||transfers!=2)
		log_error("RPM-SMD always-on disable: error=%d enabled=%d transfers=%u use_count=%u",
			disable_always,regulator_is_enabled(l4),transfers,l4->rdev->use_count);
	check(disable_always==EPERM&&transfers==2,
		"an always-on rail refuses to disable");
	/* Release the framework startup votes so the fixture can be removed. */
	s1->rdev->use_count=0;
	l4->rdev->use_count=0;

out:
	if(s1)regulator_put(s1);
	if(l4)regulator_put(l4);
	smd_test_cleanup(fixture,0);
}

static void smd_test_dirty_rollback(void){
	smd_test_fixture*fixture=&smd_test_fixture_a;
	smd_regulator_data*data;
	struct qcom_smd_regulator*vreg;
	const regulator_ops*ops;
	const qcom_smd_rpm_fake_transfer*transfer;
	int r=smd_test_init(fixture);

	if(!r)r=smd_test_add_rail(fixture,"s1","dirty-s1");
	if(!r)r=smd_test_attach_rpm(fixture,0);
	if(!r)r=smd_test_probe(fixture);
	check(r==0,"probe the dirty-request rollback fixture");
	if(r){
		smd_test_cleanup(fixture,0);
		return;
	}
	data=fixture->provider_dev.data;
	vreg=data->rails[0];
	ops=vreg->desc.ops;
	check(ops->set_voltage_sel(vreg->rdev,58)==0&&
	      ops->set_load(vreg->rdev,200000)==0&&
	      vreg->uv_updated&&vreg->load_updated,
		"retain disabled voltage and load requests");
	qcom_smd_rpm_fake_set_error(&smd_test_rpm[0],EIO);
	check(ops->enable(vreg->rdev)==EIO&&!vreg->enabled&&
	      vreg->enabled_updated&&vreg->uv_updated&&vreg->load_updated,
		"failed enable preserves all pending keys");
	qcom_smd_rpm_fake_set_error(&smd_test_rpm[0],0);
	check(ops->set_load(vreg->rdev,210000)==0,
		"send the rolled-back disable while caching a new load");
	transfer=smd_test_transfer(fixture,0);
	check(transfer&&transfer->count==12&&
	      smd_test_kvp(transfer,0,SMD_REG_KEY_SWEN,0)&&
	      !vreg->enabled_updated&&vreg->uv_updated&&vreg->load_updated,
		"ACK clears only transmitted keys and retains unsent voltage and load");
	check(ops->enable(vreg->rdev)==0,
		"enable the rail after the disabled compensation request");
	transfer=smd_test_transfer(fixture,1);
	check(transfer&&transfer->count==36&&
	      smd_test_kvp(transfer,0,SMD_REG_KEY_SWEN,1)&&
	      smd_test_kvp(transfer,1,SMD_REG_KEY_UV,1100000)&&
	      smd_test_kvp(transfer,2,SMD_REG_KEY_MA,210),
		"the next enable carries both previously unsent keys");
	qcom_smd_rpm_fake_set_error(&smd_test_rpm[0],EIO);
	check(ops->set_voltage_sel(vreg->rdev,66)==EIO&&
	      vreg->selector==58&&vreg->uV==1100000&&vreg->uv_updated,
		"failed voltage restores the cached value and keeps it dirty");
	qcom_smd_rpm_fake_set_error(&smd_test_rpm[0],0);
	check(ops->set_load(vreg->rdev,300000)==0,
		"a later load request also reconciles the rolled-back voltage");
	transfer=smd_test_transfer(fixture,2);
	check(transfer&&transfer->count==24&&
	      smd_test_kvp(transfer,0,SMD_REG_KEY_UV,1100000)&&
	      smd_test_kvp(transfer,1,SMD_REG_KEY_MA,300),
		"reconciliation sends the visible voltage and new load");
	qcom_smd_rpm_fake_set_error(&smd_test_rpm[0],EIO);
	check(ops->set_load(vreg->rdev,400000)==EIO&&
	      vreg->load==300000&&vreg->load_updated,
		"failed load restores the old aggregate and keeps it dirty");
	qcom_smd_rpm_fake_set_error(&smd_test_rpm[0],0);
	check(ops->set_voltage_sel(vreg->rdev,66)==0,
		"a later voltage request reconciles the rolled-back load");
	transfer=smd_test_transfer(fixture,3);
	check(transfer&&transfer->count==24&&
	      smd_test_kvp(transfer,0,SMD_REG_KEY_UV,1200000)&&
	      smd_test_kvp(transfer,1,SMD_REG_KEY_MA,300),
		"reconciliation sends the visible load and new voltage");
	qcom_smd_rpm_fake_set_error(&smd_test_rpm[0],EIO);
	check(ops->enable(vreg->rdev)==EIO&&vreg->enabled&&vreg->enabled_updated,
		"failed repeated enable restores the actual prior enable state");
	qcom_smd_rpm_fake_set_error(&smd_test_rpm[0],0);
	check(ops->disable(vreg->rdev)==0,"disable the rollback fixture");
	qcom_smd_rpm_fake_set_error(&smd_test_rpm[0],EIO);
	check(ops->disable(vreg->rdev)==EIO&&!vreg->enabled&&vreg->enabled_updated,
		"failed repeated disable restores the actual prior disable state");
	qcom_smd_rpm_fake_set_error(&smd_test_rpm[0],0);
	check(ops->disable(vreg->rdev)==0,"reconcile the final disabled state");
	smd_test_cleanup(fixture,0);
}

static void smd_test_retained_rollback(void){
	smd_test_fixture*fixture=&smd_test_fixture_b;
	unsigned baseline=qcom_smd_rpm_test_claim_count();
	regulator*rail=NULL;
	smd_regulator_data*data;
	int r=smd_test_init(fixture);
	if(!r)r=smd_test_attach_rpm(fixture,0);
	if(!r)r=smd_test_add_rail(fixture,"bogus","vdd-bogus");
	if(!r)r=smd_test_add_rail(fixture,"l7","vdd-l7");
	if(!r)r=smd_test_set_node_prop(fixture,"/regulators/l7",
		"regulator-always-on",0,true);
	check(!r,"build an always-on rail before an invalid child in probe order");
	if(r)goto out;
	r=smd_test_probe(fixture);
	data=fixture->provider_dev.data;
	check(r==EBUSY&&fixture->provider_dev.remove_pending&&data->count==1&&
		data->rpm==smd_test_rpm[0].rpm,
		"retain rail data and the RPM handle when rollback cannot unpublish it");
	rail=regulator_get(&fixture->consumer_dev,"vdd-l7");
	check(rail&&regulator_is_enabled(rail)==1,
		"a retained rail still has live driver state and transport");
	if(rail)rail->rdev->use_count=0;
	regulator_put(rail);
	check(!qcom_smd_regulator_core_remove(&fixture->provider_dev)&&
		!data->count&&!data->rpm&&qcom_smd_rpm_test_claim_invariant(),
		"remove retained state after the test rail is quiescent");
out:
	smd_test_cleanup(fixture,0);
	check(qcom_smd_rpm_test_claim_count()==baseline,
		"retained rollback and final removal release every claim node");
}

static void smd_test_claim_alloc_failure(void){
	smd_test_fixture*fixture=&smd_test_fixture_b;
	unsigned baseline=qcom_smd_rpm_test_claim_count();
	static const unsigned fail_after[]={0U,1U,2U};
	const of_match*match=smd_test_match("qcom,rpm-pm660-regulators");
	const struct smd_regulator_table*table=match?match->data:NULL;
	const struct smd_regulator_hw*hw=smd_test_hw(table,"l7");
	static unsigned other_owner;
	check(hw!=NULL,"find the PM660 rail resource keys");
	if(!hw)return;
	for(unsigned int attempt=0;attempt<ARRAY_SIZE(fail_after);attempt++){
		int r=smd_test_init(fixture);
		if(!r)r=smd_test_attach_rpm(fixture,0);
		if(!r)r=smd_test_add_rail(fixture,"l7","vdd-l7");
		check(!r,"build the nth claim allocation failure probe");
		if(!r){
			qcom_smd_rpm_test_fail_claim_alloc_after(
				smd_test_rpm[0].rpm,fail_after[attempt]);
			check(smd_test_probe(fixture)==ENOMEM&&
				qcom_smd_rpm_test_claim_count()==baseline,
				"unwind claims after the second or third key allocation fails");
			uint32_t keys[]={SMD_REG_KEY_SWEN,SMD_REG_KEY_UV,SMD_REG_KEY_MA};
			bool acquired=true;
			for(unsigned int i=0;i<ARRAY_SIZE(keys);i++)
				if(qcom_smd_rpm_claim_key(smd_test_rpm[0].rpm,
				   hw->resource_type,hw->resource_id,keys[i],&other_owner))acquired=false;
			check(acquired&&qcom_smd_rpm_test_claim_count()==baseline+3U,
				"another owner can acquire all released resource keys");
			qcom_smd_rpm_release_owner(smd_test_rpm[0].rpm,&other_owner);
			check(!smd_test_probe(fixture),
				"retry the regulator probe after ownership handoff");
		}
		smd_test_cleanup(fixture,0);
		check(qcom_smd_rpm_test_claim_count()==baseline,
			"allocation failure and ownership retry leave no claim nodes");
	}
}
static void smd_test_failures(void){
	smd_test_fixture*fixture=&smd_test_fixture_b;
	regulator *l1=NULL;
	bool supply_was;
	int retry,r;

	r=smd_test_init(fixture);
	check(r==0,"build the unknown-rail fixture");
	if(!r)r=smd_test_attach_rpm(fixture,0);
	if(!r)r=smd_test_add_rail(fixture,"s1","vdd-s1");
	if(!r)r=smd_test_add_rail(fixture,"l4","vdd-l4");
	if(!r)r=smd_test_add_rail(fixture,"bogus","vdd-bogus");
	check(r==0,"add two valid rails followed by an unknown rail");
	if(!r)r=smd_test_probe(fixture);
	check(r==EINVAL,"reject an unknown regulator child");
	check(!regulator_get_optional(&fixture->consumer_dev,"vdd-s1"),
		"unregister earlier rails in reverse order on failure");
	check(!regulator_get_optional(&fixture->consumer_dev,"vdd-l4"),
		"unregister every earlier rail when a later child is unknown");
	smd_test_cleanup(fixture,0);

	r=smd_test_init(fixture);
	check(r==0,"build the missing-supply fixture");
	if(!r)r=smd_test_attach_rpm(fixture,0);
	if(!r)r=smd_test_add_rail(fixture,"s1","vdd-s1");
	if(!r)r=smd_test_add_rail(fixture,"l1","vdd-l1");
	if(!r)r=smd_test_add_supply(fixture,false);
	check(r==0,"point L1 at an unregistered parent supply");
	if(!r)r=smd_test_probe(fixture);
	check(r==0,"publish rails whose parent supply is still missing");
	if(!r)l1=regulator_get(&fixture->consumer_dev,"vdd-l1");
	check(l1&&regulator_enable(l1)==EPROBE_DEFER,
		"defer enabling a rail until its supply registers");
	if(!r)r=smd_test_register_supply(fixture);
	check(r==0,"register the missing parent supply");
	supply_was=smd_test_supply.enabled;
	retry=l1?regulator_enable(l1):-1;
	check(l1&&!supply_was&&retry==0&&
	      smd_test_supply.enabled,
		"retry the rail enable after its supply appears");
	check(l1&&regulator_disable(l1)==0&&!smd_test_supply.enabled,
		"release the retried rail and its supply");
	if(l1)regulator_put(l1);
	smd_test_cleanup(fixture,0);
}

static void smd_test_pm8998(void){
	smd_test_fixture*fixture=&smd_test_fixture_b;
	regulator *s1a=NULL,*s1b=NULL,*lvs1=NULL,*bob=NULL;
	const qcom_smd_rpm_fake_transfer*transfer;
	int r;

	r=smd_test_init_compatible(fixture,"qcom,rpm-pm8998-regulators");
	check(r==0,"build the PM8998 regulator fixture");
	if(!r)r=smd_test_add_rail(fixture,"s1","vdd-s1");
	if(!r)r=smd_test_add_rail(fixture,"lvs1","vdd-lvs1");
	check(r==0,"add PM8998 SMPS and switch rails");
	if(!r)r=smd_test_attach_rpm(fixture,0);
	if(!r)r=smd_test_probe(fixture);
	check(r==0,"probe the PM8998 regulator provider");
	if(r)goto out;

	s1a=regulator_get(&fixture->consumer_dev,"vdd-s1");
	s1b=regulator_get(&fixture->consumer_dev,"vdd-s1");
	lvs1=regulator_get(&fixture->consumer_dev,"vdd-lvs1");
	check(s1a&&s1b&&lvs1,"resolve two S1 consumers and the LVS switch");
	if(!s1a||!s1b||!lvs1)goto out;
	check(regulator_count_voltages(lvs1)==0&&
	      regulator_list_voltage(lvs1,0)==EINVAL&&
	      regulator_set_voltage(lvs1,1800000,1800000)==EINVAL,
		"a switch rail exposes no voltage selectors");
	check(regulator_set_load(lvs1,1000)==ENOTSUP,
		"a switch rail reports load unsupported");
	check(regulator_enable(lvs1)==0&&
	      smd_test_switch(smd_test_transfer(fixture,0),
		SMD_REG_RESOURCE_VSA,1,true),
		"the PM8998 switch enables its VSA resource");
	check(regulator_disable(lvs1)==0,
		"disable the PM8998 switch");

	qcom_smd_rpm_fake_reset(&smd_test_rpm[0]);
	check(regulator_enable(s1a)==0&&
	      qcom_smd_rpm_fake_count(&smd_test_rpm[0])==1,
		"enable S1 with one consumer");
	check(regulator_enable(s1b)==0&&
	      qcom_smd_rpm_fake_count(&smd_test_rpm[0])==1,
		"a second consumer shares the enabled rail");
	check(regulator_set_load(s1a,100000)==0&&
	      qcom_smd_rpm_fake_count(&smd_test_rpm[0])==2,
		"the first consumer sends a milliampere request");
	transfer=smd_test_transfer(fixture,1);
	check(transfer&&transfer->count==12&&
	      transfer->resource_type==SMD_REG_RESOURCE_SMPA&&
	      transfer->resource_id==1&&
	      smd_test_kvp(transfer,0,SMD_REG_KEY_MA,100),
		"100000 uA becomes a 100 mA KVP");
	check(regulator_set_load(s1b,200000)==0,
		"the second consumer adds its own load");
	transfer=smd_test_transfer(fixture,2);
	check(transfer&&smd_test_kvp(transfer,0,SMD_REG_KEY_MA,300),
		"two consumers aggregate to 300 mA");
	check(regulator_set_load(s1a,0)==0,
		"the first consumer drops its load");
	transfer=smd_test_transfer(fixture,3);
	check(transfer&&smd_test_kvp(transfer,0,SMD_REG_KEY_MA,200),
		"dropping one load leaves the other consumer's 200 mA");

	qcom_smd_rpm_fake_set_error(&smd_test_rpm[0],EIO);
	check(regulator_set_load(s1b,50000)==EIO&&
	      qcom_smd_rpm_fake_count(&smd_test_rpm[0])==4,
		"a failed load write is reported");
	qcom_smd_rpm_fake_set_error(&smd_test_rpm[0],0);
	check(regulator_set_load(s1b,50000)==0,
		"retry the failed load write");
	transfer=smd_test_transfer(fixture,4);
	check(transfer&&smd_test_kvp(transfer,0,SMD_REG_KEY_MA,50),
		"the retry keeps the aggregate consistent at 50 mA");

	check(regulator_disable(s1a)==0&&regulator_disable(s1b)==0,
		"disable both S1 consumers");
	qcom_smd_rpm_fake_reset(&smd_test_rpm[0]);
	check(regulator_set_load(s1a,400000)==0&&
	      qcom_smd_rpm_fake_count(&smd_test_rpm[0])==0,
		"cache a disabled load without an RPM write");
	check(regulator_enable(s1a)==0&&
	      qcom_smd_rpm_fake_count(&smd_test_rpm[0])==1,
		"enable flushes the cached load");
	transfer=smd_test_transfer(fixture,0);
	check(transfer&&transfer->count==24&&
	      smd_test_kvp(transfer,0,SMD_REG_KEY_SWEN,1)&&
	      smd_test_kvp(transfer,1,SMD_REG_KEY_MA,450),
		"the enable carries swen and the 450 mA aggregate");
	check(regulator_disable(s1a)==0,
		"disable the reloaded S1 rail");

out:
	if(s1a)regulator_put(s1a);
	if(s1b)regulator_put(s1b);
	if(lvs1)regulator_put(lvs1);
	smd_test_cleanup(fixture,0);

	r=smd_test_init_compatible(fixture,"qcom,rpm-pmi8998-regulators");
	check(r==0,"build the PMI8998 BOB fixture");
	if(!r)r=smd_test_add_rail(fixture,"bob","vdd-bob");
	if(!r)r=smd_test_attach_rpm(fixture,0);
	if(!r)r=smd_test_probe(fixture);
	check(r==0,"probe the PMI8998 regulator provider");
	if(r)goto bob_out;
	bob=regulator_get(&fixture->consumer_dev,"vdd-bob");
	check(bob&&regulator_count_voltages(bob)==84&&
	      regulator_list_voltage(bob,0)==1824000&&
	      regulator_list_voltage(bob,83)==4480000,
		"the PMI8998 BOB maps its full selector range");
	check(bob&&regulator_set_load(bob,1000)==ENOTSUP,
		"the BOB reports load unsupported");
	check(bob&&regulator_enable(bob)==0&&
	      smd_test_switch(smd_test_transfer(fixture,0),
		SMD_REG_RESOURCE_BOBB,1,true),
		"the BOB enables the BOBB resource");
	check(bob&&regulator_set_voltage(bob,1952000,1952000)==0,
		"the BOB accepts a new voltage");
	transfer=smd_test_transfer(fixture,1);
	check(transfer&&smd_test_kvp(transfer,0,SMD_REG_KEY_UV,1952000)&&
	      regulator_get_voltage(bob)==1952000,
		"the BOB sends its voltage as a uv KVP");
	check(bob&&regulator_disable(bob)==0,
		"disable the PMI8998 BOB");

bob_out:
	if(bob)regulator_put(bob);
	smd_test_cleanup(fixture,0);
}

static void smd_test_pm660(void){
	smd_test_fixture*pm660=&smd_test_fixture_a;
	smd_test_fixture*pm660l=&smd_test_fixture_b;
	regulator *s1=NULL,*l8=NULL,*s3=NULL,*s5=NULL,*l9=NULL,*l10=NULL;
	regulator *bob=NULL,*bob2=NULL;
	const qcom_smd_rpm_fake_transfer*transfer;
	int r;

	r=smd_test_init_compatible(pm660,"qcom,rpm-pm660-regulators");
	check(r==0,"build the PM660 regulator fixture");
	if(!r)r=smd_test_add_rail(pm660,"s1","vdd-s1");
	if(!r)r=smd_test_add_rail(pm660,"l8","vdd-l8");
	check(r==0,"add PM660 SMPS and HT LDO rails");
	if(!r)r=smd_test_attach_rpm(pm660,0);
	if(!r)r=smd_test_probe(pm660);
	check(r==0,"probe the PM660 regulator provider");
	if(r)goto out;

	r=smd_test_init_compatible(pm660l,"qcom,rpm-pm660l-regulators");
	check(r==0,"build the PM660L regulator fixture");
	if(!r)r=smd_test_add_rail(pm660l,"s3","vdd-s3");
	if(!r)r=smd_test_add_rail(pm660l,"s5","vdd-s5");
	if(!r)r=smd_test_add_rail(pm660l,"l9","vdd-l9");
	if(!r)r=smd_test_add_rail(pm660l,"l10","vdd-l10");
	if(!r)r=smd_test_add_rail(pm660l,"bob","vdd-bob");
	check(r==0,"add PM660L RWC/RWM, RWLC/RWLM and BOB rails");
	if(!r)r=smd_test_attach_rpm(pm660l,1);
	if(!r)r=smd_test_probe(pm660l);
	check(r==0,"probe the PM660L regulator provider");
	if(r)goto out;

	s1=regulator_get(&pm660->consumer_dev,"vdd-s1");
	l8=regulator_get(&pm660->consumer_dev,"vdd-l8");
	s3=regulator_get(&pm660l->consumer_dev,"vdd-s3");
	s5=regulator_get(&pm660l->consumer_dev,"vdd-s5");
	l9=regulator_get(&pm660l->consumer_dev,"vdd-l9");
	l10=regulator_get(&pm660l->consumer_dev,"vdd-l10");
	bob=regulator_get(&pm660l->consumer_dev,"vdd-bob");
	bob2=regulator_get(&pm660l->consumer_dev,"vdd-bob");
	check(s1&&l8&&s3&&s5&&l9&&l10&&bob&&bob2,
		"resolve rails from both PM660 providers");
	if(!s1||!l8||!s3||!s5||!l9||!l10||!bob||!bob2)goto out;

	check(regulator_count_voltages(s1)==200&&
	      regulator_list_voltage(s1,0)==355000&&
	      regulator_list_voltage(s1,199)==1350000,
		"PM660 fast SMPS maps its full selector range");
	check(regulator_count_voltages(l8)==63&&
	      regulator_list_voltage(l8,0)==1504000&&
	      regulator_list_voltage(l8,62)==2000000,
		"PM660 HT low-voltage PLDO maps both ends");
	check(regulator_list_voltage(s3,0)==355000&&
	      regulator_list_voltage(s5,199)==1350000&&
	      regulator_list_voltage(l9,0)==312000&&
	      regulator_list_voltage(l10,124)==1304000&&
	      regulator_count_voltages(bob)==85&&
	      regulator_list_voltage(bob,0)==1800000&&
	      regulator_list_voltage(bob,84)==4488000,
		"PM660L RWC/RWM, RWLC/RWLM and BOB map their ranges");

	qcom_smd_rpm_fake_reset(&smd_test_rpm[0]);
	qcom_smd_rpm_fake_reset(&smd_test_rpm[1]);
	check(regulator_enable(s1)==0&&
	      qcom_smd_rpm_fake_count(&smd_test_rpm[0])==1,
		"enable PM660 S1 through its own transport");
	transfer=smd_test_transfer(pm660,0);
	check(transfer&&transfer->resource_type==SMD_REG_RESOURCE_SMPA&&
	      transfer->resource_id==1&&
	      smd_test_switch(transfer,SMD_REG_RESOURCE_SMPA,1,true),
		"PM660 S1 requests SMPA id 1");
	check(qcom_smd_rpm_fake_count(&smd_test_rpm[1])==0,
		"PM660 traffic does not reach the PM660L transport");

	check(regulator_enable(s3)==0&&
	      qcom_smd_rpm_fake_count(&smd_test_rpm[1])==1&&
	      qcom_smd_rpm_fake_count(&smd_test_rpm[0])==1,
		"enable PM660L S3 without touching PM660");
	check(smd_test_switch(smd_test_transfer(pm660l,0),
		SMD_REG_RESOURCE_RWCX,0,true),
		"PM660L S3 requests RWCX id 0");
	check(regulator_enable(s5)==0&&
	      smd_test_switch(smd_test_transfer(pm660l,1),
		SMD_REG_RESOURCE_RWMX,0,true),
		"PM660L S5 requests RWMX id 0");
	check(regulator_enable(l9)==0&&
	      smd_test_switch(smd_test_transfer(pm660l,2),
		SMD_REG_RESOURCE_RWLC,0,true),
		"PM660L L9 requests RWLC id 0");
	check(regulator_enable(l10)==0&&
	      smd_test_switch(smd_test_transfer(pm660l,3),
		SMD_REG_RESOURCE_RWLM,0,true),
		"PM660L L10 requests RWLM id 0");
	check(regulator_enable(bob)==0&&
	      smd_test_switch(smd_test_transfer(pm660l,4),
		SMD_REG_RESOURCE_BOBB,1,true),
		"PM660L BOB requests BOBB id 1");

	check(regulator_set_voltage(s3,1000000,1000000)==0&&
	      qcom_smd_rpm_fake_count(&smd_test_rpm[1])==6,
		"PM660L S3 accepts a voltage while enabled");
	transfer=smd_test_transfer(pm660l,5);
	check(transfer&&transfer->resource_type==SMD_REG_RESOURCE_RWCX&&
	      transfer->resource_id==0&&transfer->count==12&&
	      smd_test_kvp(transfer,0,SMD_REG_KEY_UV,1000000),
		"PM660L S3 keeps its RWCX id in the voltage request");
	check(regulator_get_voltage(s3)==1000000&&
	      qcom_smd_rpm_fake_count(&smd_test_rpm[0])==1,
		"PM660L voltage state stays in its own provider");
	check(regulator_set_load(bob,50000)==ENOTSUP&&
	      regulator_set_load(bob2,0)==ENOTSUP,
		"the PM660L BOB reports load unsupported");

	check(regulator_disable(s3)==0&&regulator_disable(s5)==0&&
	      regulator_disable(l9)==0&&regulator_disable(l10)==0&&
	      regulator_disable(bob)==0&&regulator_disable(s1)==0,
		"disable every enabled PM660/PM660L rail");

out:
	if(s1)regulator_put(s1);
	if(l8)regulator_put(l8);
	if(s3)regulator_put(s3);
	if(s5)regulator_put(s5);
	if(l9)regulator_put(l9);
	if(l10)regulator_put(l10);
	if(bob)regulator_put(bob);
	if(bob2)regulator_put(bob2);
	smd_test_cleanup(pm660l,1);
	smd_test_cleanup(pm660,0);
}


extern driver smd_ds_resource_driver;
extern driver smd_ds_voter_driver;

typedef struct smd_ds_fixture{
	uint8_t storage[SMD_TEST_TREE_SIZE];
	fdt tree;
	device resource_dev;
	device voter_dev[SMD_DS_MAX_VOTERS];
	device consumer_dev;
	unsigned int probed_voters;
	unsigned int rpm_index;
	bool resource_probed;
}smd_ds_fixture;

static int smd_ds_tree_init(smd_ds_fixture*fixture){
	int root;

	memzero(fixture,sizeof(*fixture));
	if(fdt_create_empty_tree(fixture->storage,sizeof(fixture->storage))!=0)
		return ENOMEM;
	fixture->tree=fixture->storage;
	root=fdt_path_offset(fixture->tree,"/");
	if(root<0||fdt_setprop_u32(fixture->tree,root,"#address-cells",1)||
	   fdt_setprop_u32(fixture->tree,root,"#size-cells",1))return EINVAL;
	if(qcom_smd_rpm_fake_init(&smd_test_rpm[0],"smd-ds-rpm"))
		return EIO;
	qcom_smd_rpm_test_set_timeout(smd_test_rpm[0].rpm,SMD_TEST_TIMEOUT_MS);
	fixture->rpm_index=0;
	fixture->resource_dev.parent=&smd_test_rpm[0].provider;
	return 0;
}

static int smd_ds_set_u32(smd_ds_fixture*fixture,int node,
	const char*name,uint32_t value){
	return fdt_setprop_u32(fixture->tree,node,name,value);
}

static int smd_ds_set_bool(smd_ds_fixture*fixture,int node,const char*name){
	uint32_t value=0;
	return fdt_setprop(fixture->tree,node,name,&value,sizeof(value));
}

static int smd_ds_add_resource(smd_ds_fixture*fixture,const char*path,
	const char*name,uint32_t id,uint32_t type){
	int root=fdt_path_offset(fixture->tree,"/");
	int node;

	if(root<0)return -root;
	node=fdt_add_subnode(fixture->tree,root,path);
	if(node<0)return -node;
	if(fdt_setprop_string(fixture->tree,node,"compatible",
	   "qcom,rpm-smd-regulator-resource"))return EINVAL;
	if(fdt_setprop_string(fixture->tree,node,"qcom,resource-name",name))
		return EINVAL;
	if(smd_ds_set_u32(fixture,node,"qcom,resource-id",id))return EINVAL;
	if(smd_ds_set_u32(fixture,node,"qcom,regulator-type",type))return EINVAL;
	if(type==SMD_DS_TYPE_LDO&&fdt_setprop_string(fixture->tree,node,
	   "qcom,regulator-hw-type","pmic5-ldo"))return EINVAL;
	if(type==SMD_DS_TYPE_BOB&&fdt_setprop_string(fixture->tree,node,
	   "qcom,regulator-hw-type","pmic5-bob"))return EINVAL;
	fixture->resource_dev.of.match=&smd_ds_resource_driver.of[0];
	fixture->resource_dev.of.fdt=&fixture->tree;
	fixture->resource_dev.of.node=node;
	if(!fixture->resource_dev.data)
		fixture->resource_dev.data=zalloc(smd_ds_resource_driver.data_size);
	if(!fixture->resource_dev.data)return ENOMEM;
	return 0;
}

static int smd_ds_add_voter(smd_ds_fixture*fixture,const char*name,uint32_t set){
	int parent=fixture->resource_dev.of.node;
	int node;

	if(parent<0)return EINVAL;
	node=fdt_add_subnode(fixture->tree,parent,name);
	if(node<0)return -node;
	if(fdt_setprop_string(fixture->tree,node,"compatible",
	   "qcom,rpm-smd-regulator"))return EINVAL;
	if(fdt_setprop_string(fixture->tree,node,"regulator-name",name))
		return EINVAL;
	if(smd_ds_set_u32(fixture,node,"qcom,set",set))return EINVAL;
	return node;
}

static int smd_ds_probe_resource(smd_ds_fixture*fixture){
	int r=smd_ds_resource_probe(&fixture->resource_dev);
	if(!r)fixture->resource_probed=true;
	return r;
}

static int smd_ds_probe_voter(smd_ds_fixture*fixture,int node){
	device*dev=&fixture->voter_dev[fixture->probed_voters];
	int r;

	dev->of.match=&smd_ds_voter_driver.of[0];
	dev->of.fdt=&fixture->tree;
	dev->of.node=node;
	dev->parent=&fixture->resource_dev;
	if(!dev->data)dev->data=zalloc(smd_ds_voter_driver.data_size);
	if(!dev->data)return ENOMEM;
	r=smd_ds_voter_probe(dev);
	if(!r)fixture->probed_voters++;
	return r;
}

static void smd_ds_cleanup(smd_ds_fixture*fixture){
	while(fixture->probed_voters){
		device*dev=&fixture->voter_dev[--fixture->probed_voters];
		if(dev->data)smd_ds_voter_remove(dev);
		free(dev->data);
		dev->data=NULL;
	}
	if(fixture->resource_probed)
		(void)smd_ds_resource_remove(&fixture->resource_dev);
	free(fixture->resource_dev.data);
	fixture->resource_dev.data=NULL;
	qcom_smd_rpm_fake_cleanup(&smd_test_rpm[fixture->rpm_index]);
	memzero(fixture,sizeof(*fixture));
}

static const qcom_smd_rpm_fake_transfer*smd_ds_transfer(
	smd_ds_fixture*fixture,unsigned int index
){
	return qcom_smd_rpm_fake_get(&smd_test_rpm[fixture->rpm_index],index);
}

static bool smd_ds_kvp(const qcom_smd_rpm_fake_transfer*transfer,
	unsigned int index,const char*name,uint32_t value){
	uint32_t key=0;
	size_t length=strlen(name);
	if(length>sizeof(key))length=sizeof(key);
	for(size_t i=0;i<length;i++)key|=(uint32_t)(uint8_t)name[i]<<(i*8U);
	return smd_test_kvp(transfer,index,key,value);
}

static uint32_t smd_ds_key(const char*name){
	uint32_t key=0;
	size_t length=strlen(name);
	if(length>sizeof(key))length=sizeof(key);
	for(size_t i=0;i<length;i++)key|=(uint32_t)(uint8_t)name[i]<<(i*8U);
	return key;
}

static void smd_test_downstream(void){
	static smd_ds_fixture fixture;
	regulator *a=NULL,*b=NULL;
	const qcom_smd_rpm_fake_transfer*transfer;
	int node_a,node_b,node_c,r;

	r=smd_ds_tree_init(&fixture);
	check(r==0,"build the downstream regulator fixture");
	if(r)return;
	r=smd_ds_add_resource(&fixture,"regs","rwcx",0,SMD_DS_TYPE_SMPS);
	check(r==0,"add a downstream SMPS resource");
	if(!r)r=smd_ds_set_u32(&fixture,fixture.resource_dev.of.node,
		"qcom,hpm-min-load",100000);
	check(r==0,"set the resource HPM load threshold");
	if(!r)r=(node_a=smd_ds_add_voter(&fixture,"voter-a",1))<0?-node_a:0;
	if(!r)r=smd_ds_set_u32(&fixture,node_a,"qcom,init-enable",1);
	if(!r)r=smd_ds_set_u32(&fixture,node_a,"qcom,init-voltage",1050000);
	if(!r)r=(node_b=smd_ds_add_voter(&fixture,"voter-b",2))<0?-node_b:0;
	if(!r)r=smd_ds_set_u32(&fixture,node_b,"qcom,init-voltage",1000000);
	if(!r)r=smd_ds_set_bool(&fixture,node_b,"qcom,always-send-voltage");
	if(!r)r=(node_c=smd_ds_add_voter(&fixture,"voter-c",1))<0?-node_c:0;
	if(!r)r=smd_ds_set_u32(&fixture,node_c,"qcom,init-frequency",7);
	/* Later subnode insertions move earlier offsets. */
	node_a=fdt_path_offset(fixture.tree,"/regs/voter-a");
	node_b=fdt_path_offset(fixture.tree,"/regs/voter-b");
	node_c=fdt_path_offset(fixture.tree,"/regs/voter-c");
	if(!r&&(node_a<0||node_b<0||node_c<0))r=EINVAL;
	check(r==0,"add active, sleep and active-only voters");
	if(r)goto out;
	r=smd_ds_probe_resource(&fixture);
	check(r==0,"probe the downstream resource");
	if(r)goto out;
	check(qcom_smd_rpm_fake_count(&smd_test_rpm[0])==0&&
	      fixture.resource_dev.data!=NULL,
		"probing a resource sends no RPM request");
	r=smd_ds_probe_voter(&fixture,node_a);
	if(!r)r=smd_ds_probe_voter(&fixture,node_b);
	if(!r)r=smd_ds_probe_voter(&fixture,node_c);
	check(r==0,"probe the downstream voters");
	check(qcom_smd_rpm_fake_count(&smd_test_rpm[0])==0,
		"voter probing without defaults sends nothing");
	if(r)goto out;
	a=regulator_get(&fixture.consumer_dev,"voter-a");
	b=regulator_get(&fixture.consumer_dev,"voter-b");
	check(a&&b,"resolve active and sleep voters by rail name");
	if(!a||!b)goto out;
	check(regulator_is_enabled(a)==1&&
	      regulator_get_voltage(a)==1050000&&
	      regulator_get_voltage(b)==1000000,
		"voters publish their initial enable and voltage state");
	check(regulator_enable(a)==0&&
	      qcom_smd_rpm_fake_count(&smd_test_rpm[0])==2,
		"enabling the active voter sends active and sleep sets");
	transfer=smd_ds_transfer(&fixture,0);
	check(transfer&&transfer->state==QCOM_SMD_RPM_ACTIVE_STATE&&
	      transfer->resource_type==smd_ds_key("rwcx")&&
	      transfer->resource_id==0&&transfer->count==36&&
	      smd_ds_kvp(transfer,0,"swen",1)&&
	      smd_ds_kvp(transfer,1,"uv",1050000)&&
	      smd_ds_kvp(transfer,2,"freq",7),
		"the active set carries enable, voltage and frequency");
	transfer=smd_ds_transfer(&fixture,1);
	check(transfer&&transfer->state==QCOM_SMD_RPM_SLEEP_STATE&&
	      transfer->count==12&&smd_ds_kvp(transfer,0,"uv",1000000),
		"the sleep set carries only the differing sleep vote");
	check(regulator_enable(b)==0,
		"enable the sleep-only voter");
	transfer=smd_ds_transfer(&fixture,2);
	check(transfer&&transfer->state==QCOM_SMD_RPM_SLEEP_STATE&&
	      transfer->count==12&&smd_ds_kvp(transfer,0,"swen",1),
		"the sleep set gains the sleep voter enable");
	check(qcom_smd_rpm_fake_count(&smd_test_rpm[0])==3,
		"an active-only rail is not rewritten for a sleep change");
	check(regulator_set_load(a,200000)==0,
		"set an active load vote");
	transfer=smd_ds_transfer(&fixture,3);
	check(transfer&&transfer->state==QCOM_SMD_RPM_ACTIVE_STATE&&
	      smd_ds_kvp(transfer,0,"ma",200),
		"the load vote becomes a milliampere KVP");
	check(regulator_set_mode(a,REGULATOR_MODE_IDLE)==0,
		"set the SMPS to its low-power mode");
	transfer=smd_ds_transfer(&fixture,4);
	check(transfer&&smd_ds_kvp(transfer,0,"ma",99)&&
	      regulator_get_mode(a)==REGULATOR_MODE_IDLE,
		"an idle SMPS votes just under the HPM threshold");
	check(regulator_disable(a)==0,
		"disable the active voter");
	transfer=smd_ds_transfer(&fixture,5);
	check(transfer&&transfer->state==QCOM_SMD_RPM_ACTIVE_STATE&&
	      transfer->count==12&&smd_ds_kvp(transfer,0,"swen",0),
		"disabling sends the enable key without voltage or load");

out:
	if(a)regulator_put(a);
	if(b)regulator_put(b);
	smd_ds_cleanup(&fixture);
}

static void smd_test_downstream_defaults(void){
	static smd_ds_fixture fixture;
	const qcom_smd_rpm_fake_transfer*transfer;
	int node,r;

	r=smd_ds_tree_init(&fixture);
	check(r==0,"build the downstream defaults fixture");
	if(r)return;
	r=smd_ds_add_resource(&fixture,"bobs","boba",1,SMD_DS_TYPE_BOB);
	check(r==0,"add a downstream BOB resource");
	if(!r)r=smd_ds_set_bool(&fixture,fixture.resource_dev.of.node,
		"qcom,send-defaults");
	if(!r)r=(node=smd_ds_add_voter(&fixture,"voter-bob",3))<0?-node:0;
	if(!r)r=smd_ds_set_u32(&fixture,node,"qcom,init-enable",1);
	if(!r)r=smd_ds_set_u32(&fixture,node,"qcom,init-voltage",1900000);
	if(!r)r=smd_ds_set_u32(&fixture,node,"qcom,init-bob-mode",
		SMD_DS_MODE_AUTO);
	check(r==0,"add a BOB voter asking for defaults");
	if(!r)r=smd_ds_probe_resource(&fixture);
	check(r==0,"probe the downstream BOB resource");
	if(!r)r=smd_ds_probe_voter(&fixture,node);
	check(r==0,"probe the downstream BOB voter");
	check(qcom_smd_rpm_fake_count(&smd_test_rpm[0])==1,
		"send-defaults emits exactly one request");
	transfer=smd_ds_transfer(&fixture,0);
	check(transfer&&transfer->state==QCOM_SMD_RPM_ACTIVE_STATE&&
	      transfer->resource_type==smd_ds_key("boba")&&
	      transfer->resource_id==1&&transfer->count==36&&
	      smd_ds_kvp(transfer,0,"swen",1)&&
	      smd_ds_kvp(transfer,1,"uv",1900000)&&
	      smd_ds_kvp(transfer,2,"bobm",6),
		"the BOB defaults carry enable, voltage and PMIC5 auto mode");
	smd_ds_cleanup(&fixture);
}

static int smd_ds_try_voter(smd_ds_fixture*fixture,int node){
	device dev;
	int r;

	memzero(&dev,sizeof(dev));
	dev.of.match=&smd_ds_voter_driver.of[0];
	dev.of.fdt=&fixture->tree;
	dev.of.node=node;
	dev.parent=&fixture->resource_dev;
	dev.data=zalloc(smd_ds_voter_driver.data_size);
	if(!dev.data)return ENOMEM;
	r=smd_ds_voter_probe(&dev);
	if(!r)r=smd_ds_voter_remove(&dev);
	free(dev.data);
	return r;
}

static void smd_test_downstream_errors(void){
	static smd_ds_fixture fixture;
	device duplicate;
	int node,r;

	r=smd_ds_tree_init(&fixture);
	check(r==0,"build the downstream rejection fixture");
	if(r)return;
	r=smd_ds_add_resource(&fixture,"regs","smpa",2,7);
	check(r==0,"describe a resource with an unknown type");
	check(smd_ds_probe_resource(&fixture)==EINVAL,
		"reject an unknown regulator type");
	smd_ds_cleanup(&fixture);

	r=smd_ds_tree_init(&fixture);
	check(r==0,"rebuild the rejection fixture");
	if(r)return;
	r=smd_ds_add_resource(&fixture,"regs","rwcx",0,SMD_DS_TYPE_SMPS);
	if(!r)r=smd_ds_probe_resource(&fixture);
	check(r==0,"probe a valid downstream resource");
	smd_ds_add_resource(&fixture,"regs2","rwcx",0,SMD_DS_TYPE_SMPS);
	duplicate=(device){
		.of={
			.match=&smd_ds_resource_driver.of[0],
			.fdt=&fixture.tree,
			.node=fixture.resource_dev.of.node,
		},
		.parent=&smd_test_rpm[0].provider,
		.data=zalloc(smd_ds_resource_driver.data_size),
	};
	check(duplicate.data&&smd_ds_resource_probe(&duplicate)==EEXIST,
		"reject a second provider for the same RPM parameter");
	free(duplicate.data);
	smd_ds_cleanup(&fixture);

	r=smd_ds_tree_init(&fixture);
	check(r==0,"rebuild the voter rejection fixture");
	if(r)return;
	r=smd_ds_add_resource(&fixture,"regs","rwcx",0,SMD_DS_TYPE_SMPS);
	if(!r)r=smd_ds_probe_resource(&fixture);
	check(r==0,"probe the resource for bad voters");
	if(r)goto voters_out;
	node=smd_ds_add_voter(&fixture,"bad-set-zero",0);
	check(node>=0&&smd_ds_try_voter(&fixture,node)==EINVAL,
		"reject qcom,set without an active or sleep bit");
	node=smd_ds_add_voter(&fixture,"bad-set-extra",4);
	check(node>=0&&smd_ds_try_voter(&fixture,node)==EINVAL,
		"reject unknown qcom,set bits");
	node=smd_ds_add_voter(&fixture,"bad-key",1);
	if(node>=0&&!smd_ds_set_u32(&fixture,node,"qcom,init-bogus",1))
		check(smd_ds_try_voter(&fixture,node)==EINVAL,
			"reject an unknown qcom,init key");
	node=smd_ds_add_voter(&fixture,"bad-voltage",1);
	if(node>=0&&!smd_ds_set_u32(&fixture,node,"qcom,init-voltage-level",3)&&
	   !qcom_smd_rpm_claim_key(smd_test_rpm[0].rpm,smd_ds_key("rwcx"),0,
	   smd_ds_key("vlvl"),&duplicate))
		check(smd_ds_try_voter(&fixture,node)==EEXIST,
			"reject a voter whose RPM key another provider owns");
	else check(false,"claim the conflicting RPM key");
	qcom_smd_rpm_release_key(smd_test_rpm[0].rpm,smd_ds_key("rwcx"),0,
		smd_ds_key("vlvl"),&duplicate);
	(void)r;
voters_out:
	smd_ds_cleanup(&fixture);
}
static int qcom_smd_regulator_selftest(void){
	unsigned baseline=qcom_smd_rpm_test_claim_count();
	smd_test_tables();
	smd_test_claim_alloc_failure();
	smd_test_behavior();
	smd_test_autostart();
	smd_test_dirty_rollback();
	smd_test_retained_rollback();
	smd_test_failures();
	smd_test_pm8998();
	smd_test_pm660();
	smd_test_downstream();
	smd_test_downstream_defaults();
	smd_test_downstream_errors();
	check(qcom_smd_rpm_test_claim_count()==baseline,
		"all probe failure, rollback and destroy paths leave no claim allocations");
	log_info("Qualcomm RPM-SMD regulator self test: %u passed, %u failed",
		smd_test_passed,smd_test_failed);
	return smd_test_failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_smd_regulator,"qcom-smd-regulator",
	"Qualcomm RPM-SMD regulator ranges, dirty requests and lifecycle",
	qcom_smd_regulator_selftest,SELFTEST_DEFAULT);
