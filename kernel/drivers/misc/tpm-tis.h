/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef KERNEL_DRIVERS_MISC_TPM_TIS_H
#define KERNEL_DRIVERS_MISC_TPM_TIS_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/task/sync.h>

#define TPM_TIS_CHAR_MAJOR 224U
#define TPM_TIS_MAX_BUFFER 4096U

typedef struct tpm_tis tpm_tis;
struct file;
typedef int(*tpm_tis_submit_fn)(
	void*data,const uint8_t*command,size_t command_len,
	uint8_t*response,size_t*response_len
);

struct tpm_tis{
	device*dev;
	const char*transport;
	uint32_t did_vid;
	unsigned index;
	unsigned open_count;
	uint64_t identity;
	mutex command_lock;
	ipcbus_kmethod*command;
	ipcbus_kproperty*state;
	char name[32];
	char path[64];
	tpm_tis_submit_fn submit;
	void*transport_data;
	bool online;
	bool indexed;
	bool published;
};

extern int tpm_tis_register(tpm_tis*tpm,device*dev,const char*transport,
	uint32_t did_vid,tpm_tis_submit_fn submit,void*transport_data);
extern int tpm_tis_unregister(tpm_tis*tpm);
extern bool tpm_tis_is_file(const struct file*fo);
extern uint64_t tpm_tis_file_identity(const struct file*fo);
extern int tpm_tis_execute(tpm_tis*tpm,const uint8_t*command,size_t command_len,
	uint8_t*response,size_t*response_len);

typedef void(*tpm_tis_observer)(void);
#define REGISTER_TPM_TIS_OBSERVER(_name,_callback) \
	INITDATA(tpm_tis_observer_##_name,INITDATA_TPM_OBSERVER,_callback)

#endif
