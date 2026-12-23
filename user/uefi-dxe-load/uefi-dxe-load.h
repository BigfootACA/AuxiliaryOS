/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_UEFI_DXE_LOAD_H
#define AUXILIARYOS_USER_UEFI_DXE_LOAD_H

#include<aux/efi.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define UEFI_DXE_PATH_MAX AUX_EFI_PATH_MAX
#define UEFI_DXE_ARGUMENT_BYTES AUX_EFI_ARGUMENT_BYTES
#define UEFI_DXE_ERROR_MAX 192U
#define UEFI_DXE_RESULT_MAX 256U
#define UEFI_DXE_LINE_MAX 160U
/* A composed line: the longest path, the longest result and their words. */
#define UEFI_DXE_TEXT_MAX (UEFI_DXE_PATH_MAX+UEFI_DXE_RESULT_MAX+96U)
#define UEFI_DXE_RUNTIMES_MAX AUX_EFI_LIST_MAX
/* The kernel maps ids <= 1 onto the default runtime, so id 1 always works. */
#define UEFI_DXE_DEFAULT_RUNTIME UINT64_C(1)

typedef struct uefi_dxe_config{
	char path[UEFI_DXE_PATH_MAX];
	int image_fd;
	bool has_image_fd;
	char arguments[UEFI_DXE_ARGUMENT_BYTES];
	uint32_t arguments_size;
	uint64_t runtime;
	uint64_t generation;
}uefi_dxe_config;

typedef struct uefi_dxe_result{
	uint64_t runtime;
	uint64_t generation;
	uint64_t status;
	int32_t exit_code;
	bool status_valid;
	uint32_t exit_data_size;
	char exit_data[UEFI_DXE_RESULT_MAX];
}uefi_dxe_result;

extern void uefi_dxe_config_init(uefi_dxe_config*config);
/* A load needs a file: empty, oversized or unterminated paths are refused. */
extern int uefi_dxe_set_path(
	uefi_dxe_config*config,const char*path,char*error,size_t length
);
/* Opens a file under /efi without following symbolic links. */
extern int uefi_dxe_open_path(const char*path);
extern int uefi_dxe_set_fd(
	uefi_dxe_config*config,int fd,char*error,size_t length
);
extern int uefi_dxe_set_runtime(
	uefi_dxe_config*config,uint64_t id,uint64_t generation,
	char*error,size_t length
);
/* Appends one NUL-terminated LoadOptions word to the configuration. */
extern int uefi_dxe_add_argument(
	uefi_dxe_config*config,const char*argument,char*error,size_t length
);
extern int uefi_dxe_validate(const uefi_dxe_config*config,char*error,size_t length);
/* NULL when the value is not an EFI status this tool names. */
extern const char* uefi_dxe_status_name(uint64_t status);
extern void uefi_dxe_format_result(const uefi_dxe_result*result,char*out,size_t length);
/* "el0, live, 900/1024 pages free": the supporting line of a runtime row. */
extern void uefi_dxe_format_runtime(const aux_efi_domain_info*info,char*out,size_t length);
extern int uefi_dxe_scan(
	int bus,aux_efi_domain_info*infos,size_t capacity,size_t*count,
	char*error,size_t length
);
/* Loads and starts the image in the chosen runtime; the result survives errors. */
extern int uefi_dxe_load(
	int bus,const uefi_dxe_config*config,uefi_dxe_result*result,
	char*error,size_t length
);
/* Stops every EFI application in the runtime; an idle runtime is released. */
extern int uefi_dxe_unload(int bus,uint64_t id,uint64_t generation,char*error,size_t length);

#endif
