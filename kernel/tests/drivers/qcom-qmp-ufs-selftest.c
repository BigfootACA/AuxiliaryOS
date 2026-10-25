/* SPDX-License-Identifier: GPL-2.0 */
#include"../../drivers/soc/phy/qcom/qcom-qmp-ufs/qcom-qmp-ufs.h"
#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>

struct ufs_reg_fixture{
	unsigned index;
	unsigned log[8];
	unsigned*count;
	bool enabled;
	int fail;
};

static int ufs_reg_enable(regulator_dev*rdev){
	struct ufs_reg_fixture*f=regulator_get_drvdata(rdev);
	f->log[(*f->count)++]=f->index;
	if(f->fail)return f->fail;
	f->enabled=true;
	return 0;
}

static int ufs_reg_disable(regulator_dev*rdev){
	struct ufs_reg_fixture*f=regulator_get_drvdata(rdev);
	f->log[(*f->count)++]=f->index;
	f->enabled=false;
	return 0;
}

static const regulator_ops ufs_reg_ops={
	.enable=ufs_reg_enable,
	.disable=ufs_reg_disable,
};

static int qcom_qmp_ufs_selftest(void){
	static bool ran;
	static int result;
	uint32_t registers[QPHY_V3_PCS_UFS_LINECFG_DISABLE/sizeof(uint32_t)+1]={0};
	struct qmp_phy_cfg cfg={
		.rx_linecfg_disable=QPHY_V3_PCS_UFS_LINECFG_DISABLE,
		.has_rx_linecfg=true,
	};
	qcom_qmp_ufs qmp={
		.cfg=&cfg,
		.pcs={.base=(uint8_t*)registers,.length=sizeof(registers)},
	};
	phy lane = {.ops = &qmp_ufs_phy_ops, .private = &qmp, .mode = PHY_MODE_UFS_HS_B};
	device owner = {.status = DEVICE_STARTED};
	phy *lanes[] = {&lane};
	phy_provider provider = {.dev = &owner, .phys = lanes, .count = 1};
	phy_configure_opts_ufs config={.set_rx_linecfg=true};
	const driver*driver;
	of_match*base_match=NULL,*pineapple_match=NULL;
	const struct qmp_phy_cfg*phy_cfg=NULL;
	static const char*const supplies[QMP_UFS_MAX_VREGS]={
		"qmp-ufs-test-vdda-phy","qmp-ufs-test-vdda-pll",
		"qmp-ufs-test-vdd-phy-gdsc","qmp-ufs-test-vdda-qref",
	};
	static regulator_desc descs[QMP_UFS_MAX_VREGS];
	static regulator_config configs[QMP_UFS_MAX_VREGS];
	static regulator_dev*rdevs[QMP_UFS_MAX_VREGS];
	static device reg_dev;
	static struct ufs_reg_fixture fixtures[QMP_UFS_MAX_VREGS];
	static qcom_qmp_ufs reg_qmp;
	unsigned passed=0,failed=0;
	unsigned log_count=0;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	if(ran)return result;
	ran=true;
	driver=driver_find_by_compatible("qcom,sm8650-qmp-ufs-phy",sizeof("qcom,sm8650-qmp-ufs-phy")-1,&base_match);
	check(driver&&driver_find_by_compatible(
		"qcom,ufs-phy-qmp-v4-pineapple",sizeof("qcom,ufs-phy-qmp-v4-pineapple")-1,
		&pineapple_match
	)==driver&&base_match&&pineapple_match&&base_match->data==pineapple_match->data,
		"bind the downstream UFS PHY alias to the SM8650 configuration");
	phy_cfg=base_match?base_match->data:NULL;
	check(phy_cfg&&phy_cfg->num_vregs==2&&
		strcmp(phy_cfg->vreg_list[0].supply,"vdda-phy")==0&&
		strcmp(phy_cfg->vreg_list[1].supply,"vdda-pll")==0,
		"keep the two mainline UFS PHY analog supplies");
	for(unsigned i=0;i<QMP_UFS_MAX_VREGS;i++){
		fixtures[i].index=i;
		fixtures[i].count=&log_count;
		descs[i]=(regulator_desc){.name=supplies[i],.ops=&ufs_reg_ops};
		configs[i]=(regulator_config){.dev=&reg_dev,.driver_data=&fixtures[i]};
		rdevs[i]=regulator_register(&descs[i],&configs[i]);
		reg_qmp.vregs[i]=rdevs[i]?regulator_get(NULL,supplies[i]):NULL;
	}
	check(rdevs[0]&&rdevs[1]&&rdevs[2]&&rdevs[3]&&
		reg_qmp.vregs[0]&&reg_qmp.vregs[1]&&reg_qmp.vregs[2]&&reg_qmp.vregs[3],
		"register the UFS PHY domain, QREF and analog supplies");
	fixtures[0].fail=EIO;
	check(qmp_ufs_enable_regulators(&reg_qmp)==EIO&&
		log_count==5&&fixtures[2].log[0]==2&&fixtures[3].log[1]==3&&
		fixtures[0].log[2]==0&&fixtures[3].log[3]==3&&fixtures[2].log[4]==2&&
		!fixtures[0].enabled&&!fixtures[1].enabled&&
		!fixtures[2].enabled&&!fixtures[3].enabled,
		"enable domain then QREF and unwind them when an analog rail fails");
	fixtures[0].fail=0;
	log_count=0;
	check(qmp_ufs_enable_regulators(&reg_qmp)==0,"enable all UFS PHY supplies");
	check(log_count==4&&fixtures[2].log[0]==2&&fixtures[3].log[1]==3&&
		fixtures[0].log[2]==0&&fixtures[1].log[3]==1&&
		fixtures[0].enabled&&fixtures[1].enabled&&
		fixtures[2].enabled&&fixtures[3].enabled,
		"enable the UFS PHY domain and QREF before the analog rails");
	log_count=0;
	qmp_ufs_disable_regulators(&reg_qmp);
	check(log_count==4&&fixtures[1].log[0]==1&&fixtures[0].log[1]==0&&
		fixtures[3].log[2]==3&&fixtures[2].log[3]==2&&
		!fixtures[0].enabled&&!fixtures[1].enabled&&
		!fixtures[2].enabled&&!fixtures[3].enabled,
		"disable the UFS PHY rails in reverse order");
	for(unsigned i=0;i<QMP_UFS_MAX_VREGS;i++){
		if(reg_qmp.vregs[i])regulator_put(reg_qmp.vregs[i]);
		if(rdevs[i])regulator_unregister(rdevs[i]);
	}
	result = phy_provider_register(&provider);
	if (result)
		return result;
	registers[QPHY_V3_PCS_UFS_LINECFG_DISABLE/sizeof(uint32_t)]=UINT32_MAX;
	config.rx_linecfg_enabled=true;
	check(phy_configure(&lane,&config)==0,"enable QMP v3 UFS RX LineCfg");
	check(!(registers[QPHY_V3_PCS_UFS_LINECFG_DISABLE/sizeof(uint32_t)]&QMP_UFS_RX_LINECFG_DISABLE),"clear QMP v3 RX LineCfg disable bit");
	config.rx_linecfg_enabled=false;
	check(phy_configure(&lane,&config)==0,"disable QMP v3 UFS RX LineCfg");
	check(registers[QPHY_V3_PCS_UFS_LINECFG_DISABLE/sizeof(uint32_t)]&QMP_UFS_RX_LINECFG_DISABLE,"set QMP v3 RX LineCfg disable bit");
	cfg.has_rx_linecfg=false;
	check(phy_configure(&lane,&config)==ENOTSUP,"reject RX LineCfg control on an unsupported PHY");
	check(phy_provider_unregister(&provider) == 0, "unregister QMP UFS test PHY");
	result=failed?EIO:0;
	log_info("=== Qualcomm QMP UFS self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return result;
}

REGISTER_DRIVER_SELFTEST(qcom_qmp_ufs,"qcom-qmp-ufs","Qualcomm QMP UFS self test",qcom_qmp_ufs_selftest,SELFTEST_DEFAULT);
