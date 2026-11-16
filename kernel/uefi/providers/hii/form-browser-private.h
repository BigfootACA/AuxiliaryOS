/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_HII_FORM_BROWSER_PRIVATE_H
#define KERNEL_UEFI_HII_FORM_BROWSER_PRIVATE_H

#include"database-private.h"
#include"ifr-private.h"
#include<efi/protocols/form_browser2.h>
#include<efi/protocols/simple_text_input_ex.h>

#define EFI_HII_BROWSER_STRING_UNIT_LIMIT 4096U
#define EFI_HII_BROWSER_KEY_CAPACITY 32U
#define EFI_HII_BROWSER_RANGE_LIMIT 64U

typedef enum efi_form_browser_method{
	EFI_FORM_BROWSER_SEND_FORM,
	EFI_FORM_BROWSER_BROWSER_CALLBACK,
	EFI_FORM_BROWSER_METHOD_COUNT,
}efi_form_browser_method;

typedef struct efi_hii_browser_session{
	efi_hii_ifr ifr;
	efi_hii_database*hii;
	efi_hii_ifr_set*set;
	efi_hii_ifr_form*form;
	size_t cursor;
	efi_browser_action_request request;
	mutex lock;
	efi_key_data keys[EFI_HII_BROWSER_KEY_CAPACITY];
	unsigned key_head;
	unsigned key_count;
	unsigned refs;
	bool active;
	bool ready;
	bool closing;
}efi_hii_browser_session;

typedef struct efi_form_browser_state{
	efi_hii_database*hii;
	uintn_t stubs;
	uintn_t interface;
	uintn_t handle;
	mutex lock;
	efi_hii_browser_session*session;
}efi_form_browser_state;

extern efi_status efi_hii_browser_method(efi_form_browser_state*state,unsigned method,const uint64_t*args);
extern efi_status efi_hii_browser_key(efi_form_browser_state*state,const efi_key_data*key);
extern bool efi_hii_browser_ready(efi_form_browser_state*state);
extern efi_browser_action_request efi_hii_browser_request(efi_form_browser_state*state);
extern void efi_hii_browser_clear(efi_form_browser_state*state);

#endif
