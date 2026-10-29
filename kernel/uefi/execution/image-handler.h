/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_UEFI_EXECUTION_IMAGE_HANDLER_H
#define KERNEL_UEFI_EXECUTION_IMAGE_HANDLER_H

#include"execution-private.h"

int efi_image_load_header(exec_loader*loader);
int efi_image_prepare(exec_loader*loader,const exec_request*request,exec_image*result);
int efi_image_fini(exec_loader*loader);

#endif
