/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include"usb-selftest-private.h"
#include"../../../drivers/usb/gadget/fastboot/fastboot.h"

void test_usb_fastboot_bridge(void){
	const fastboot_backend*backend=fastboot_bridge_backend();
	char value[64]={0};
	check(backend&&backend->oem&&backend->flash&&
	      backend->download_begin&&backend->download_data&&
	      backend->download_end,
	      "expose the fastboot bridge backend");
	check(backend&&backend->oem(backend->private,"install-manifest",
	      value,sizeof(value))==ENOTCONN,
	      "reject install-manifest without a claimed installation daemon");
	check(backend&&backend->oem(backend->private,"install-commit",
	      value,sizeof(value))==ENOTCONN,
	      "reject install-commit without a claimed installation daemon");
	check(backend&&backend->flash(backend->private,"system")==ENOTCONN,
	      "reject flashing without a claimed installation daemon");
#ifdef CONFIG_SELFTEST
	check(!fastboot_driver_selftest(),
	      "select the bridge per command after a late claim");
#endif
}
