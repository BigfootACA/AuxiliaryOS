/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "virtio-scsi-timeout-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<kernel/core/log.h>
#include<kernel/storage/scsi.h>
#include<kernel/task/sync.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/storage/scsi/virtio-scsi/virtio-scsi-internal.h"

typedef struct vscsi_recovery_fake{
	int abort_result;
	int reset_result;
	unsigned aborts;
	unsigned resets;
	bool completed;
	bool stopping;
}vscsi_recovery_fake;

static int vscsi_fake_abort(void*argument){
	vscsi_recovery_fake*fake=argument;
	fake->aborts++;
	if(!fake->abort_result)fake->completed=true;
	return fake->abort_result;
}

static bool vscsi_fake_drain(void*argument){
	return ((vscsi_recovery_fake*)argument)->completed;
}

static int vscsi_fake_lun_reset(void*argument){
	vscsi_recovery_fake*fake=argument;
	fake->resets++;
	if(!fake->reset_result)fake->completed=true;
	return fake->reset_result;
}

static int vscsi_fake_io(vscsi_recovery_fake*fake){
	return fake->stopping?ENODEV:0;
}

static int vscsi_short_queue(scsi_command*command){
	command->resid=60;
	command->status=SCSI_STATUS_GOOD;
	return 0;
}

static bool vscsi_short_transfer_selftest(void){
	static const scsi_host_template template={
		.name="virtio-scsi-short-fake",.timeout_ms=5000,.timeout_max_ms=30000,
		.queuecommand=vscsi_short_queue,
	};
	scsi_host*host=zalloc(sizeof(*host));
	scsi_device*device=zalloc(sizeof(*device));
	scsi_result result={0};
	uint8_t data[96];
	uint8_t cdb[6]={SCSI_OP_INQUIRY,0,0,0,sizeof(data),0};
	if(!host||!device){free(host);free(device);return false;}
	host->template=&template;
	host->online=true;
	mutex_init(&host->lock,"vscsi-short-fake");
	device->host=host;
	device->online=true;
	int r=scsi_execute_timeout_result(device,cdb,sizeof(cdb),SCSI_DATA_FROM_DEVICE,
		data,sizeof(data),NULL,5000,true,&result);
	if(r||result.transferred!=36||result.status!=SCSI_STATUS_GOOD){
		free(device);free(host);
		return false;
	}
	r=scsi_execute_timeout_result(device,cdb,sizeof(cdb),SCSI_DATA_FROM_DEVICE,
		data,sizeof(data),NULL,5000,false,&result);
	free(device);free(host);
	return r==EIO;
}

static int vscsi_timeout_selftest(void){
	bool valid=!vscsi_request_expired(100,5099,5000)&&
		vscsi_request_expired(100,5100,5000)&&
		vscsi_request_expired(UINT64_MAX-2U,2U,5U)&&
		vscsi_short_transfer_selftest();
	vscsi_recovery_fake fake={0};
	valid=valid&&!vscsi_timeout_recover(
		&fake,vscsi_fake_abort,vscsi_fake_drain,vscsi_fake_lun_reset
	)&&fake.aborts==1&&!fake.resets&&fake.completed&&!vscsi_fake_io(&fake);
	fake=(vscsi_recovery_fake){.abort_result=EIO};
	valid=valid&&!vscsi_timeout_recover(
		&fake,vscsi_fake_abort,vscsi_fake_drain,vscsi_fake_lun_reset
	)&&fake.aborts==1&&fake.resets==1&&fake.completed&&!vscsi_fake_io(&fake);
	if(!valid)log_error("FAIL: virtio-scsi request deadline bounds a stalled backend");
	return valid?0:EIO;
}

REGISTER_DRIVER_SELFTEST(vscsi_timeout,"virtio-scsi-timeout",
	"VirtIO SCSI request timeout",vscsi_timeout_selftest,SELFTEST_DEFAULT);
