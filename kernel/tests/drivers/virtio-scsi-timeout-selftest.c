/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "virtio-scsi-timeout-test"
#include<defines.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/storage/scsi/virtio-scsi/virtio-scsi-internal.h"

static int vscsi_timeout_selftest(void){
	bool valid=!vscsi_request_expired(100,5099,5000)&&
		vscsi_request_expired(100,5100,5000)&&
		vscsi_request_expired(UINT64_MAX-2U,2U,5U);
	if(!valid)log_error("FAIL: virtio-scsi request deadline bounds a stalled backend");
	return valid?0:EIO;
}

REGISTER_DRIVER_SELFTEST(vscsi_timeout,"virtio-scsi-timeout",
	"VirtIO SCSI request timeout",vscsi_timeout_selftest,SELFTEST_DEFAULT);
