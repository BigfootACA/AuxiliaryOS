/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/soc/qcom/ice/qcom-ice.h"
#include<kernel/tests/selftest.h>

static int qcom_ice_selftest(void){
	qcom_ice ice={.provider=true,.ready=true,.hardware_supported=true};
	uint32_t*registers=zalloc(QCOM_ICE_REG_ADVANCED_CONTROL+sizeof(*registers));
	unsigned passed=0,failed=0;
	if(!registers)return ENOMEM;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	spinlock_init(&ice.lock);
	ice.base=(uint8_t*)registers;
	ice.length=QCOM_ICE_REG_ADVANCED_CONTROL+sizeof(*registers);
	check(qcom_ice_enable(&ice)==0&&ice.clocks_enabled,"enable supported ICE hardware without a key-programming API");
	check(
		registers[QCOM_ICE_REG_ADVANCED_CONTROL/sizeof(*registers)]==QCOM_ICE_OPTIMIZATION_ENABLE,
		"program ICE advanced control in hardware-only mode"
	);
	check(qcom_ice_suspend(&ice)==0&&!ice.clocks_enabled,"suspend hardware-only ICE after UFS release");
	check(
		qcom_ice_get_reference(&ice)==0&&ice.users==1,
		"acquire supported ICE hardware without requiring key programming"
	);
	check(!qcom_ice_get_supported_key_type(&ice),"do not advertise an unavailable ICE key type");
	qcom_ice_put(&ice);
	check(!ice.users,"release a hardware-only ICE provider reference");
	ice.hardware_supported=false;
	check(qcom_ice_get_reference(&ice)==ENOTSUP&&!ice.users,"reject unsupported ICE hardware");
	ice.hardware_supported=true;
	ice.key_programming_available=true;
	check(qcom_ice_get_reference(&ice)==0&&ice.users==1,"acquire a ready ICE key-programming provider");
	ice.removing=true;
	check(qcom_ice_get_reference(&ice)==EPROBE_DEFER&&ice.users==1,"defer new ICE users while the provider is removing");
	ice.removing=false;
	ice.users=UINT_MAX;
	check(qcom_ice_get_reference(&ice)==EOVERFLOW&&ice.users==UINT_MAX,"reject an overflowing ICE provider reference count");
	ice.users=1;
	qcom_ice_put(&ice);
	check(!ice.users,"release an ICE provider reference without freeing provider storage");
	free(registers);
	log_info("=== Qualcomm ICE self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_ice,"qcom-ice","Qualcomm ICE provider self test",qcom_ice_selftest,SELFTEST_DEFAULT);
