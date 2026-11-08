// SPDX-License-Identifier: GPL-2.0-only
#include"../../drivers/misc/qcom-eud.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/mm/mmio.h>
#include<kernel/tests/selftest.h>

static int qcom_eud_selftest(void){
	static bool ran;
	static int result;
	device_mem base={
		.base=0x88000000U,.real=0x88000000U,.length=0x101cU,
	};
	device_mem mode={
		.base=0x1fc0000U,.real=0x1fc0000U,.length=4U,
	};
	device dev={.res=&base};
	uint8_t*mapped=NULL;
	uint8_t*registers=NULL;
	uint64_t manager=0;
	bool valid=false;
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
	check(qcom_eud_parse_resources(&dev,&mapped,&manager,&valid)==0&&
		mapped==(uint8_t*)(uintptr_t)base.base&&!valid&&!manager,
		"accept a node with only the EUD register region");
	base.next=&mode;
	check(qcom_eud_parse_resources(&dev,&mapped,&manager,&valid)==0&&
		valid&&manager==mode.real,
		"use the optional mode-manager region when present");
	mode.length=2U;
	check(qcom_eud_parse_resources(&dev,&mapped,&manager,&valid)==EINVAL,
		"reject a truncated mode-manager region");
	base.length=0x10U;
	mode.length=4U;
	check(qcom_eud_parse_resources(&dev,&mapped,&manager,&valid)==EINVAL,
		"reject a truncated EUD register region");
	registers=zalloc(0x101cU);
	check(registers!=NULL,"allocate EUD firmware handoff registers");
	if(registers){
		mmio_write32(registers+0x1018U,1);
		mmio_write32(registers+0x24U,0xa5);
		mmio_write32(registers+0x74U,0x5a);
		check(!qcom_eud_init_detach(registers)&&
			!mmio_read32(registers+0x1018U)&&
			!mmio_read32(registers+0x1014U)&&
			mmio_read32(registers+0x24U)==0xa5&&
			mmio_read32(registers+0x74U)==0x5a,
			"detach inherited firmware state without changing mode or interrupts");
		check(!qcom_eud_init_detach(registers),
			"accept firmware that already left EUD detached");
		mmio_write32(registers+0x1014U,1);
		mmio_write32(registers+0x1018U,1);
		check(qcom_eud_init_detach(registers)==EBUSY&&
			mmio_read32(registers+0x1014U)==1&&
			mmio_read32(registers+0x1018U)==1,
			"preserve an enabled EUD session");
		free(registers);
	}
	check(qcom_eud_init_detach(NULL)==EINVAL,
		"reject handoff without mapped registers");
	result=failed?EIO:0;
	log_info("=== Qualcomm EUD self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return result;
}

REGISTER_DRIVER_SELFTEST(qcom_eud,"qcom-eud","Qualcomm EUD self test",qcom_eud_selftest,SELFTEST_DEFAULT);
