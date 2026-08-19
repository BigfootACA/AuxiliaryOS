/* SPDX-License-Identifier: GPL-2.0-or-later */
/* VMware PVSCSI protocol layout regression tests. */

#define TAG "pvscsi-test"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/storage/scsi/pvscsi/pvscsi-protocol.h"

static int pvscsi_protocol_selftest(void){
	pvscsi_setup_rings setup={0};
	pvscsi_request request={0};
	pvscsi_completion completion={0};
	unsigned passed=0,failed=0;
	#define check(_condition,_message) do{ \
		if(_condition){passed++;log_debug("PASS: %s",_message);} \
		else{failed++;log_error("FAIL: %s",_message);} \
	}while(0)

	check(
		PVSCSI_REQUEST_ENTRIES==32U&&PVSCSI_COMPLETION_ENTRIES==128U,
		"derive one-page request and completion ring depths"
	);
	check(
		offsetof(pvscsi_request,cdb)==40U&&
		offsetof(pvscsi_request,target)==67U&&
		offsetof(pvscsi_completion,host_status)==20U,
		"preserve the device-visible descriptor offsets"
	);
	setup.request_pages=pvscsi_cpu_to_le32(1U);
	setup.rings_state_pfn=pvscsi_cpu_to_le64(UINT64_C(0x123456789));
	check(
		pvscsi_le32_to_cpu(setup.request_pages)==1U&&
		pvscsi_le64_to_cpu(setup.rings_state_pfn)==UINT64_C(0x123456789),
		"round-trip setup descriptor little-endian fields"
	);
	request.context=pvscsi_cpu_to_le64(UINT64_C(0x1122334455667788));
	request.flags=pvscsi_cpu_to_le32(PVSCSI_FLAG_DIR_TO_HOST);
	request.cdb_length=16U;
	request.target=15U;
	request.tag=PVSCSI_SIMPLE_QUEUE_TAG;
	check(
		pvscsi_le64_to_cpu(request.context)==UINT64_C(0x1122334455667788)&&
		pvscsi_le32_to_cpu(request.flags)==PVSCSI_FLAG_DIR_TO_HOST&&
		request.cdb_length==16U&&request.target==15U&&
		request.tag==PVSCSI_SIMPLE_QUEUE_TAG,
		"encode a direct-data request descriptor"
	);
	completion.context=request.context;
	completion.data_length=pvscsi_cpu_to_le64(4096U);
	completion.sense_length=pvscsi_cpu_to_le32(32U);
	completion.host_status=pvscsi_cpu_to_le16(PVSCSI_HOST_SUCCESS);
	completion.scsi_status=pvscsi_cpu_to_le16(PVSCSI_SCSI_GOOD);
	check(
		pvscsi_le64_to_cpu(completion.context)==UINT64_C(0x1122334455667788)&&
		pvscsi_le64_to_cpu(completion.data_length)==4096U&&
		pvscsi_le32_to_cpu(completion.sense_length)==32U&&
		pvscsi_le16_to_cpu(completion.host_status)==PVSCSI_HOST_SUCCESS&&
		pvscsi_le16_to_cpu(completion.scsi_status)==PVSCSI_SCSI_GOOD,
		"decode a successful completion descriptor"
	);

	log_info("PVSCSI protocol self test: %u passed, %u failed",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	pvscsi,"pvscsi","VMware PVSCSI protocol self test",
	pvscsi_protocol_selftest,SELFTEST_DEFAULT
);
