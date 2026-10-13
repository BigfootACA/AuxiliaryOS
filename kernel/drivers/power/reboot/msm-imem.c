/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm IMEM restart reason and download state support. */

#define TAG "msm-imem"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/of.h>
#include<kernel/core/reboot.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/mmio.h>
#include<platform.h>

#define MSM_IMEM_REASON_NORMAL       0x77665501U
#define MSM_IMEM_REASON_BOOTLOADER   0x77665500U
#define MSM_IMEM_REASON_RECOVERY     0x77665502U
#define MSM_IMEM_REASON_RTC          0x77665503U
#define MSM_IMEM_REASON_DMVERITY_BAD 0x77665508U
#define MSM_IMEM_REASON_DMVERITY_ENF 0x77665509U
#define MSM_IMEM_REASON_KEYS_CLEAR   0x7766550aU

#define MSM_IMEM_ROLE_REASON 0U
#define MSM_IMEM_ROLE_DLOAD  1U
#define MSM_IMEM_ROLE_DIAG   2U
#define MSM_IMEM_ROLE_COOKIE 3U
#define MSM_IMEM_ROLE_EMERGENCY 4U

typedef struct msm_imem_state{
	void*restart_reason;
	void*dload_type;
	void*dload_cookie;
	void*emergency_cookie;
	void*diag_dload;
	size_t diag_size;
	size_t dload_cookie_size;
	size_t emergency_cookie_size;
	unsigned references;
	bool notifier_registered;
}msm_imem_state;

static msm_imem_state msm_imem;

static uint32_t msm_imem_reason(const kern_reboot_notify_data*data){
	const char*command;
	size_t length;
	if(!data||!data->arg||!data->len)return MSM_IMEM_REASON_NORMAL;
	command=data->arg;
	length=data->len;
	if(length>=10U&&!memcmp(command,"bootloader",10U))return MSM_IMEM_REASON_BOOTLOADER;
	if(length>=8U&&!memcmp(command,"recovery",8U))return MSM_IMEM_REASON_RECOVERY;
	if(length>=3U&&!memcmp(command,"rtc",3U))return MSM_IMEM_REASON_RTC;
	if(length>=25U&&!memcmp(command,"dm-verity device corrupted",25U))return MSM_IMEM_REASON_DMVERITY_BAD;
	if(length>=20U&&!memcmp(command,"dm-verity enforcing",20U))return MSM_IMEM_REASON_DMVERITY_ENF;
	if(length>=10U&&!memcmp(command,"keys clear",10U))return MSM_IMEM_REASON_KEYS_CLEAR;
	return MSM_IMEM_REASON_NORMAL;
}

static void msm_imem_clear_diag(void){
	uint8_t*base;
	if(!msm_imem.diag_dload||!msm_imem.diag_size)return;
	base=msm_imem.diag_dload;
	for(size_t offset=0;offset+sizeof(uint32_t)<=msm_imem.diag_size;offset+=sizeof(uint32_t))
		mmio_write32(base+offset,0);
	mem_barrier();
}

static void msm_imem_clear_words(void*address,size_t size){
	uint8_t*base=address;
	if(!base)return;
	for(size_t offset=0;offset+sizeof(uint32_t)<=size;offset+=sizeof(uint32_t))
		mmio_write32(base+offset,0);
}

static void msm_imem_reboot(kern_reboot_notify_data*data){
	if(unlikely(!data))return;
	if(data->mode!=REBOOT_REBOOT_COLD&&data->mode!=REBOOT_REBOOT_WARM&&data->mode!=REBOOT_POWER_OFF)return;
	if(msm_imem.restart_reason)mmio_write32(msm_imem.restart_reason,msm_imem_reason(data));
	if(msm_imem.dload_type)mmio_write32(msm_imem.dload_type,0);
	msm_imem_clear_words(msm_imem.dload_cookie,msm_imem.dload_cookie_size);
	msm_imem_clear_words(msm_imem.emergency_cookie,msm_imem.emergency_cookie_size);
	msm_imem_clear_diag();
	mem_barrier();
}

static unsigned msm_imem_role(device*dev){
	if(of_is_compatible(&dev->of,"qcom,msm-imem-restart_reason"))return MSM_IMEM_ROLE_REASON;
	if(of_is_compatible(&dev->of,"qcom,msm-imem-dload-type"))return MSM_IMEM_ROLE_DLOAD;
	if(of_is_compatible(&dev->of,"qcom,msm-imem-download_mode"))return MSM_IMEM_ROLE_COOKIE;
	if(of_is_compatible(&dev->of,"qcom,msm-imem-emergency_download_mode"))return MSM_IMEM_ROLE_EMERGENCY;
	return MSM_IMEM_ROLE_DIAG;
}

static int msm_imem_probe(device*dev){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	uint64_t physical,size;
	void*mapped;
	unsigned role;
	int r;
	if(unlikely(!dev))return EINVAL;
	role=msm_imem_role(dev);
	if(of_address_to_resource(&dev->of,0,&physical,&size)!=0||size<sizeof(uint32_t)||physical>UINTN_MAX)return ERANGE;
	if((role==MSM_IMEM_ROLE_DIAG||role==MSM_IMEM_ROLE_COOKIE||role==MSM_IMEM_ROLE_EMERGENCY)&&size>SIZE_MAX)return ERANGE;
	mapped=(void*)mm_map_kernel_phy_mem(
		(uintn_t)physical,
		role>=MSM_IMEM_ROLE_DIAG?(size_t)size:sizeof(uint32_t),
		MEM_MMIO,
		flags
	);
	if(!mapped)return errno?:ENOMEM;
	if(role==MSM_IMEM_ROLE_REASON)msm_imem.restart_reason=mapped;
	else if(role==MSM_IMEM_ROLE_DLOAD)msm_imem.dload_type=mapped;
	else if(role==MSM_IMEM_ROLE_COOKIE)msm_imem.dload_cookie=mapped,msm_imem.dload_cookie_size=(size_t)size;
	else if(role==MSM_IMEM_ROLE_EMERGENCY)msm_imem.emergency_cookie=mapped,msm_imem.emergency_cookie_size=(size_t)size;
	else msm_imem.diag_dload=mapped,msm_imem.diag_size=(size_t)size;
	if(role==MSM_IMEM_ROLE_COOKIE)msm_imem_clear_words(mapped,(size_t)size);
	if(role==MSM_IMEM_ROLE_EMERGENCY)msm_imem_clear_words(mapped,(size_t)size);
	if(role==MSM_IMEM_ROLE_DLOAD)mmio_write32(mapped,0);
	if(role==MSM_IMEM_ROLE_DIAG)msm_imem_clear_diag();
	msm_imem.references++;
	if(!msm_imem.notifier_registered){
		r=kern_reboot_notify_register(REBOOT_PRIO_EARLY,msm_imem_reboot,NULL);
		if(r){
			msm_imem.references--;
			if(role==MSM_IMEM_ROLE_REASON)msm_imem.restart_reason=NULL;
			else if(role==MSM_IMEM_ROLE_DLOAD)msm_imem.dload_type=NULL;
			else if(role==MSM_IMEM_ROLE_COOKIE)msm_imem.dload_cookie=NULL,msm_imem.dload_cookie_size=0;
			else if(role==MSM_IMEM_ROLE_EMERGENCY)msm_imem.emergency_cookie=NULL,msm_imem.emergency_cookie_size=0;
			else msm_imem.diag_dload=NULL,msm_imem.diag_size=0;
			return r;
		}
		msm_imem.notifier_registered=true;
	}
	return 0;
}

static int msm_imem_remove(device*dev){
	unsigned role;
	int r;
	if(unlikely(!dev))return EINVAL;
	role=msm_imem_role(dev);
	if(role==MSM_IMEM_ROLE_REASON)msm_imem.restart_reason=NULL;
	else if(role==MSM_IMEM_ROLE_DLOAD)msm_imem.dload_type=NULL;
	else if(role==MSM_IMEM_ROLE_COOKIE)msm_imem.dload_cookie=NULL,msm_imem.dload_cookie_size=0;
	else if(role==MSM_IMEM_ROLE_EMERGENCY)msm_imem.emergency_cookie=NULL,msm_imem.emergency_cookie_size=0;
	else msm_imem.diag_dload=NULL,msm_imem.diag_size=0;
	if(msm_imem.references)msm_imem.references--;
	if(!msm_imem.references&&msm_imem.notifier_registered){
		r=kern_reboot_notify_unregister(REBOOT_PRIO_EARLY,msm_imem_reboot,NULL);
		if(r&&r!=ENOENT)return r;
		msm_imem.notifier_registered=false;
	}
	return 0;
}

static of_match msm_imem_matches[]={
	{"qcom,msm-imem-restart_reason",NULL},
	{"qcom,msm-imem-dload-type",NULL},
	{"qcom,msm-imem-download_mode",NULL},
	{"qcom,msm-imem-emergency_download_mode",NULL},
	{"qcom,msm-imem-diag-dload",NULL},
	{NULL,NULL},
};

static driver msm_imem_driver={
	.id="msm-imem",
	.name="Qualcomm IMEM restart state",
	.type=DRIVER_GENERIC,
	.probe=msm_imem_probe,
	.remove=msm_imem_remove,
	.of=msm_imem_matches,
};
REGISTER_DRIVER(msm_imem_driver);
