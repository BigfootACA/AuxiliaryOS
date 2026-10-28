/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "novatek-firmware-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>
#include "../../drivers/interaction/input/touchscreen/novatek-nt36532/novatek-nt36532.h"

static unsigned passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: %s",message);
	}
}

static void check_source(nvt_ts*ts,const char*payload,const char*partition){
	file*writer=NULL;
	int r=nvt_fw_request(ts);
	check(!r&&ts->fw&&ts->fw->size==strlen(payload)&&
		!memcmp(ts->fw->data,payload,strlen(payload))&&strstr(ts->fw->name,partition),
		"load the selected image directly from its firmware partition");
	if(ts->fw){
		r=file_open(NULL,&writer,ts->fw->name,FILE_WRITE);
		check(r==EROFS&&!writer,"firmware partition URL denies writes");
		if(writer)file_unref(writer);
		release_firmware(ts->fw);
		ts->fw=NULL;
	}
}

static int novatek_firmware_selftest(void){
	char mode[16];
	if(!cmdline_get_value(mode,sizeof(mode),"novatek_firmware_fixture"))return ENODEV;
	nvt_ts*ts=zalloc(sizeof(*ts));
	if(!ts)return ENOMEM;
	passed=failed=0;
	ts->dev=(device){.id="novatek-firmware-test"};
	int r=nvt_fw_downstream_names(ts);
	if(!strcmp(mode,"missing")){
		check(r==EPROBE_DEFER&&!ts->fw_count&&!ts->fw_names[0]&&!ts->fw_names[1],
			"defer NT36532 discovery until firmware storage appears");
	}else{
		check(!r&&ts->fw_count==2&&ts->fw_names[0]&&ts->fw_names[1],
			"discover both NT36532 panel images on storage");
		if(!r&&ts->fw_names[0]){
			ts->fw_count=1;
			check_source(ts,"nt36532-firmware-fixture","partlabel:odm");
		}
	}
	for(unsigned i=0;i<ARRAY_SIZE(ts->fw_names);i++){
		free((void*)ts->fw_names[i]);
		ts->fw_names[i]=NULL;
	}
	ts->variant=NVT_VARIANT_NT36536;
	ts->fw_count=1;
	ts->fw_names[0]=NVT36_DEFAULT_FW_NAME;
	if(!strcmp(mode,"missing")){
		r=nvt_fw_request(ts);
		check(r==EPROBE_DEFER&&!ts->fw,"defer NT36536 until vendor storage appears");
	}else check_source(ts,"nt36536-firmware-fixture","partlabel:vendor");
	release_firmware(ts->fw);
	free(ts);
	log_info("Novatek firmware self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(novatek_firmware,"novatek-firmware",
	"Novatek read-only firmware partition fixtures",novatek_firmware_selftest,SELFTEST_ALLOW_ENODEV);
