/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_HII_FORM_BROWSER_PRIVATE_H
#define KERNEL_UEFI_HII_FORM_BROWSER_PRIVATE_H

#include"database-private.h"
#include"ifr-private.h"
#include<kernel/firmware/efi-protocol.h>
#include<efi/protocols/form_browser2.h>
#include<efi/protocols/hii_popup.h>
#include<efi/protocols/simple_text_input_ex.h>

#define EFI_HII_BROWSER_STRING_UNIT_LIMIT 4096U
#define EFI_HII_BROWSER_KEY_CAPACITY 32U
#define EFI_HII_BROWSER_RANGE_LIMIT 64U

typedef enum efi_form_browser_method{
	EFI_FORM_BROWSER_SEND_FORM,
	EFI_FORM_BROWSER_BROWSER_CALLBACK,
	EFI_FORM_BROWSER_POPUP,
	EFI_FORM_BROWSER_METHOD_COUNT,
}efi_form_browser_method;

typedef struct efi_hii_browser_session{
	efi_hii_ifr ifr;
	efi_hii_database*hii;
	efi_domain*domain;
	struct efi_hii_browser_session*parent;
	struct efi_hii_browser_session*retry;
	task*owner;
	efi_hii_ifr_set*set;
	efi_hii_ifr_form*form;
	efi_hii_ifr_form*navigation_form;
	struct efi_hii_browser_storage*storage;
	efi_hii_ifr_form*submit_form;
	efi_hii_ifr_question*submit_question;
	size_t navigation_cursor;
	size_t cursor;
	efi_browser_action_request request;
	mutex lock;
	wait_queue wake;
	efi_key_data keys[EFI_HII_BROWSER_KEY_CAPACITY];
	unsigned key_head;
	unsigned key_count;
	unsigned refs;
	bool active;
	bool ready;
	bool closing;
	bool callbacks_started;
	bool storage_enabled;
	bool storage_initialized;
	bool retryable;
	bool submit_close;
	efi_status callback_failure;
	unsigned callback_action;
	size_t callback_cursor;
	efi_hii_ifr_question*callback_question;
	efi_protocol_view callback_access;
	efi_memory_region*callback_value;
	efi_memory_region*callback_request;
	efi_ifr_type_value callback_before;
	uint64_t callback_revision;
	uint8_t*callback_before_buffer;
	size_t callback_before_size;
	bool callback_before_valid;
	bool callback_before_changed;
}efi_hii_browser_session;

typedef struct efi_form_browser_state{
	efi_hii_database*hii;
	efi_domain*domain;
	uintn_t stubs;
	uintn_t interface;
	uintn_t popup_interface;
	uintn_t handle;
	mutex lock;
	efi_hii_browser_session*session;
	uint64_t popup_sequence;
	uint64_t popup_epoch;
	bool popup_active;
#ifdef CONFIG_SELFTEST
	bool test_abort;
	uintn_t test_handshake_event;
	completion browser_ready;
	completion popup_string_read;
	completion popup_flush;
#endif
}efi_form_browser_state;

extern efi_status efi_hii_browser_method(
	efi_provider_call*call,efi_form_browser_state*state,unsigned method,const uint64_t*args
);
extern efi_status efi_hii_browser_key(efi_form_browser_state*state,const efi_key_data*key);
extern bool efi_hii_browser_ready(efi_form_browser_state*state);
extern efi_browser_action_request efi_hii_browser_request(efi_form_browser_state*state);
extern void efi_hii_browser_clear(efi_form_browser_state*state);
extern efi_status efi_hii_browser_storage_start(
	efi_provider_call*call,efi_hii_browser_session*session,bool route,
	efi_hii_ifr_form*form,efi_hii_ifr_question*question
);
extern efi_status efi_hii_browser_storage_resume(
	efi_provider_call*call,efi_hii_browser_session*session,efi_status status
);
extern void efi_hii_browser_storage_release(efi_hii_browser_session*session);
extern bool efi_hii_browser_storage_routing(const efi_hii_browser_session*session);
extern efi_status efi_hii_popup_method(
	efi_provider_call*call,efi_form_browser_state*state,const uint64_t*args
);
extern efi_status efi_hii_popup_acquire(efi_form_browser_state*state,uint64_t*sequence);
extern void efi_hii_popup_release(efi_form_browser_state*state,uint64_t sequence);
extern uint64_t efi_hii_popup_epoch(efi_form_browser_state*state);
extern efi_status efi_hii_popup_method_epoch(
	efi_provider_call*call,efi_form_browser_state*state,const uint64_t*args,uint64_t epoch
);
#ifdef CONFIG_SELFTEST
extern void efi_hii_browser_test_abort(efi_form_browser_state*state);
extern void efi_hii_browser_test_handshake(efi_form_browser_state*state,uintn_t event);
#endif

#endif
