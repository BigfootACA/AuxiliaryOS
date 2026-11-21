/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include"usb-selftest-private.h"
#include"../../../drivers/usb/gadget/fastboot/fastboot.h"

void test_usb_fastboot_bridge(void){
	const fastboot_backend*backend=fastboot_bridge_backend();
	fastboot_session first={0},second={0};
	char value[64]={0};
	check(backend&&backend->oem&&backend->flash&&
	      backend->download_begin&&backend->download_data&&
	      backend->download_end,
	      "expose the fastboot bridge backend");
	check(backend&&backend->oem(backend->private,"install-manifest",
	      value,sizeof(value),0)==ENOTCONN,
	      "reject install-manifest without a claimed installation daemon");
	check(backend&&backend->oem(backend->private,"install-commit",
	      value,sizeof(value),0)==ENOTCONN,
	      "reject install-commit without a claimed installation daemon");
	check(backend&&backend->flash(backend->private,"system",1,1)==ENOTCONN,
	      "reject flashing without a claimed installation daemon");
	check(!fastboot_bridge_bind_session(&first),
	      "bind the first fastboot bridge session");
	check(fastboot_bridge_bind_session(&second)==EBUSY,
	      "reject a second fastboot bridge session");
	fastboot_bridge_unbind_session(&first);
	check(!fastboot_bridge_bind_session(&second),
	      "bind a replacement after the first session is removed");
	fastboot_bridge_unbind_session(&second);
#ifdef CONFIG_SELFTEST
	check(!fastboot_driver_selftest(),
	      "select the bridge per command after a late claim");
#endif
}
