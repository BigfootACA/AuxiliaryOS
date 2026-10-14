/* SPDX-License-Identifier: GPL-2.0 */
#include"../../drivers/soc/phy/qcom/qcom-qmp-ufs/qcom-qmp-ufs.h"
#include<kernel/tests/selftest.h>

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
	unsigned passed=0,failed=0;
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
