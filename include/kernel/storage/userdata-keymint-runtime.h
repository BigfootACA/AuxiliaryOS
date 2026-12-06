/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_STORAGE_USERDATA_KEYMINT_RUNTIME_H
#define KERNEL_STORAGE_USERDATA_KEYMINT_RUNTIME_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define USERDATA_METADATA_PATH "/kernel/userdata/metadata"
#define USERDATA_METADATA_WRAPPED_SIZE 100U
#define USERDATA_METADATA_PATCH_MAX 32U
#define USERDATA_METADATA_PARTUUID_MAX 64U
#define USERDATA_METADATA_DM_PARAMS_MAX 256U

typedef enum userdata_metadata_phase{
	USERDATA_METADATA_IDLE,
	USERDATA_METADATA_INPUT,
	USERDATA_METADATA_CONFIGURE,
	USERDATA_METADATA_CHARACTERISTICS,
	USERDATA_METADATA_DECRYPT,
	USERDATA_METADATA_CONVERT,
	USERDATA_METADATA_READY,
	USERDATA_METADATA_CLOSED,
	USERDATA_METADATA_POISONED,
}userdata_metadata_phase;

/* Open is reserved for the root auxinstall service in enforcing mode.
 * The service verifies the plan signature and supplies the version values in
 * its Open request. The runtime takes no version values from the cmdline.
 */
typedef struct userdata_metadata_request{
	uint32_t os_version;
	uint32_t os_patch_level;
	uint32_t vendor_patch_level;
	const char*boot_patch_level;
	size_t boot_patch_level_size;
	const char*android_patch_level;
	size_t android_patch_level_size;
	const char*userdata_partuuid;
	const char*metadata_partuuid;
	const char*dm_params;
	size_t dm_params_size;
}userdata_metadata_request;

typedef struct userdata_metadata_result{
	uint64_t lease;
	char disk[32];
}userdata_metadata_result;

typedef struct userdata_metadata_state{
	userdata_metadata_phase phase;
	int error;
	uint64_t lease;
	unsigned opens;
	unsigned conversions;
	bool poisoned;
	bool patch_older;
	bool key_present;
	char reason[64];
}userdata_metadata_state;

typedef struct userdata_metadata_provider{
	/* Acquire one existing wrapped metadata key; key bytes never leave kernel. */
	int(*acquire)(void*data,const userdata_metadata_request*request,
		uint8_t wrapped[USERDATA_METADATA_WRAPPED_SIZE],bool*converted);
	/* Install or fully unwind the mapping before returning. */
	int(*install)(void*data,const userdata_metadata_request*request,
		const uint8_t wrapped[USERDATA_METADATA_WRAPPED_SIZE],char*disk,size_t disk_size);
	int(*remove)(void*data);
	void*data;
}userdata_metadata_provider;

typedef struct userdata_metadata_runtime{
	userdata_metadata_provider provider;
	userdata_metadata_state state;
	bool conversion_used;
	bool enforcing;
}userdata_metadata_runtime;

/* S0 boot header YYYY-MM and Android security patch YYYY-MM-DD. */
extern int userdata_metadata_compare_patch(const char*header,size_t header_size,
	const char*android,size_t android_size);
extern int userdata_metadata_runtime_init(userdata_metadata_runtime*runtime,
	const userdata_metadata_provider*provider,bool enforcing);
extern int userdata_metadata_runtime_open(userdata_metadata_runtime*runtime,
	const userdata_metadata_request*request,userdata_metadata_result*result,
	bool root,bool service);
extern int userdata_metadata_runtime_close(userdata_metadata_runtime*runtime,
	uint64_t lease,bool root,bool service);
extern int userdata_metadata_runtime_state(const userdata_metadata_runtime*runtime,
	userdata_metadata_state*state);
/* The wrapped mapping owner supplies the provider before the first Open. */
extern int userdata_metadata_configure_provider(const userdata_metadata_provider*provider);

/* Register the root-only ipcbus object. Test providers may be installed first. */
extern int userdata_metadata_register(userdata_metadata_runtime*runtime);
extern void userdata_metadata_unregister(userdata_metadata_runtime*runtime);

#endif
