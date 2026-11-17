/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_HII_KEYWORD_PRIVATE_H
#define KERNEL_UEFI_HII_KEYWORD_PRIVATE_H

#include"database-private.h"
#include<efi/protocols/hii_config_keyword.h>

extern efi_status efi_hii_keyword_method(
	efi_provider_call*call,efi_hii_database*state,unsigned method,const uint64_t*args
);
extern size_t efi_hii_keyword_element_count(efi_hii_database*state);

#endif
