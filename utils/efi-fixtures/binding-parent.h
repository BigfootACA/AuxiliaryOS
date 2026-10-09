/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_BINDING_PARENT_H
#define EFI_FIXTURE_BINDING_PARENT_H

#include"binding-contract.h"

typedef struct binding_parent_api{
	efi_boot_services*boot;
	efi_handle image;
	binding_fixture_state*shared;
	binding_driver_config*drivers;
	efi_handle*root;
	efi_handle*rival;
	binding_endpoint*root_endpoint;
	const char16**phase;
	bool(*status_is)(efi_status actual,efi_status expected);
	bool(*valid)(bool condition,const char16*message);
	void(*reset_trace)(void);
	bool(*get_owner)(binding_driver_id id,binding_endpoint**owner);
	bool(*root_open_records)(binding_driver_id id,unsigned children,bool managed);
	bool(*root_disconnected)(void);
	bool(*handle_count)(uintn_t*count);
	bool(*code_page_count)(uint64_t*pages);
}binding_parent_api;

extern bool binding_override_tests(binding_parent_api*api);
extern bool binding_mutation_tests(binding_parent_api*api);
extern bool binding_auto_connect_test(binding_parent_api*api);
extern void binding_override_cleanup(binding_parent_api*api);
extern void binding_mutation_cleanup(binding_parent_api*api);
extern void binding_auto_connect_cleanup(binding_parent_api*api);

#endif
