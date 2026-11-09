/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-llcc-edac-selftest"
#include<errno.h>
#include<stdint.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/tests/selftest.h>

typedef struct llcc_edac_fixture{
	uint32_t value;
	unsigned reads;
	unsigned writes;
}llcc_edac_fixture;

static uint32_t llcc_edac_test_read(void*address){
	llcc_edac_fixture*f=address;
	f->reads++;
	return f->value;
}

static void llcc_edac_test_write(void*address,uint32_t value){
	llcc_edac_fixture*f=address;
	f->writes++;
	f->value=value;
}

#define mmio_read32 llcc_edac_test_read
#define mmio_write32 llcc_edac_test_write
#include"../../drivers/soc/edac/qcom-llcc-io.h"
#undef mmio_read32
#undef mmio_write32

static void llcc_edac_check(unsigned*passed,unsigned*failed,bool ok,const char*what){
	if(ok)(*passed)++;
	else{
		(*failed)++;
		log_error("FAIL: %s",what);
	}
}

static int llcc_edac_selftest(void){
	llcc_edac_fixture f={.value=0xa5a50041};
	llcc_mmio_region region={.base=(uint8_t*)&f,.size=sizeof(f.value)};
	unsigned passed=0,failed=0;
	int r;
	r=llcc_edac_update(&region,0,0x41,0x41);
	llcc_edac_check(&passed,&failed,!r&&f.reads==1&&!f.writes&&f.value==0xa5a50041,
		"unchanged enable bits perform one read and no write");
	f.reads=f.writes=0;
	r=llcc_edac_update(&region,0,0x41,0x40);
	llcc_edac_check(&passed,&failed,!r&&f.reads==1&&f.writes==1&&f.value==0xa5a50040,
		"changed bits perform one write and preserve unmasked bits");
	f.reads=f.writes=0;
	r=llcc_edac_update(&region,0,0,UINT32_MAX);
	llcc_edac_check(&passed,&failed,!r&&f.reads==1&&!f.writes&&f.value==0xa5a50040,
		"zero mask performs no write");
	f.reads=f.writes=0;
	r=llcc_edac_update(&region,0,0x41,0xffff0040);
	llcc_edac_check(&passed,&failed,!r&&f.reads==1&&!f.writes&&f.value==0xa5a50040,
		"value bits outside the mask do not cause writes");
	f.reads=f.writes=0;
	r=llcc_edac_update(&region,sizeof(f.value),UINT32_MAX,0);
	llcc_edac_check(&passed,&failed,r==ERANGE&&!f.reads&&!f.writes,
		"invalid register range performs no MMIO");
	r=llcc_edac_write(&region,0,f.value);
	llcc_edac_check(&passed,&failed,!r&&!f.reads&&f.writes==1,
		"full register writes remain unconditional");
	log_info("qcom-llcc-edac selftest: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_llcc_edac,"qcom-llcc-edac",
	"Qualcomm LLCC EDAC masked register updates",llcc_edac_selftest,SELFTEST_DEFAULT);
