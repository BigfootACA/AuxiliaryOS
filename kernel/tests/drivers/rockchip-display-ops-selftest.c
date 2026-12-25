/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The display core casts a DRIVER_DISPLAY driver to display_driver: each one here must really be one. */
#define TAG "rockchip-display-ops-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/interaction/display/display.h>
#include<kernel/tests/selftest.h>

#if defined(CONFIG_DISPLAY_ROCKCHIP)
static int rockchip_display_ops_selftest(void){
	static const char*const ids[]={
		"rockchip-analogix-dp","rockchip-dw-dp","rockchip-dw-mipi-dsi","rockchip-dw-mipi-dsi2",
		"rockchip-dw-hdmi","rockchip-dw-hdmi-qp",
	};
	unsigned passed=0,failed=0;
	for(size_t i=0;i<ARRAY_SIZE(ids);i++){
		const display_driver*found=(const display_driver*)driver_find_by_id(ids[i]);
		if(found&&found->driver.type==DRIVER_DISPLAY&&found->ops==&display_pipeline_ops)passed++;
		else{
			failed++;
			log_error("FAIL: rockchip-display-ops: %s has no display operations",ids[i]);
		}
	}
	log_info("rockchip-display-ops self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	rockchip_display_ops,"rockchip-display-ops","Rockchip display driver declarations",
	rockchip_display_ops_selftest,SELFTEST_DEFAULT
);
#endif
