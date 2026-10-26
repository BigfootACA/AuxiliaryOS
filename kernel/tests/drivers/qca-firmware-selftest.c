/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qca-firmware-test"
#include<defines.h>
#include<string.h>
#include<crc.h>
#include<kernel/bluetooth/qca.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

static int qca_firmware_selftest(void){
	const firmware*fw=NULL;
	int r=qca_request_firmware(&fw,"qca/gngbtfw20.mbn",NULL);
	if(r)return firmware_missing(r)?ENODEV:r;
	bool valid=fw->size>=52&&!memcmp(fw->data,"\177ELF",4);
	log_info("partition firmware %s: %zu bytes, crc32 %08x",fw->name,fw->size,crc32(fw->data,fw->size));
	release_firmware(fw);
	log_info("QCA firmware self test done: %u passed, %u failed",valid?1:0,valid?0:1);
	return valid?0:EIO;
}
REGISTER_DRIVER_SELFTEST(qca_firmware,"qca-firmware","QCA firmware partition URL",qca_firmware_selftest,SELFTEST_ALLOW_ENODEV);
