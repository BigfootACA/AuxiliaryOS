/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "arm64-mitigation-test"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/feature.h>
#include<kernel/tests/selftest.h>

extern cpu_feature*cpu_feature_lookup_by_id(const char*id);

static int run(void){
	unsigned passed=0,failed=0;
	static const char*const features[]={"spectre-v2","bhb-mitigation","ssbd","kpti"};
	for(size_t i=0;i<ARRAY_SIZE(features);i++){
		cpu_feature*feature=cpu_feature_lookup_by_id(features[i]);
		const cpu_feature_info*info=cpu_feature_get_info(feature);
		if(info&&!strcmp(info->id,features[i])&&info->name)passed++;
		else failed++,log_error("FAIL: missing %s policy",features[i]);
	}
	log_info("ARM64 mitigation self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm64_mitigation,"arm64-mitigation",
	"ARM64 Spectre, BHB, SSBD and KPTI policy",run,SELFTEST_DEFAULT);
