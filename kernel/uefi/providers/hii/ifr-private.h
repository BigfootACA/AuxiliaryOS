/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_HII_IFR_PRIVATE_H
#define KERNEL_UEFI_HII_IFR_PRIVATE_H

#include"database-private.h"
#include"string-private.h"
#include<efi/efi_ifr.h>
#include<efi/protocols/hii_browser_types.h>

#define EFI_HII_IFR_METADATA_LIMIT (8U*1024U*1024U)
#define EFI_HII_IFR_SCOPE_LIMIT 128U
#define EFI_HII_IFR_OPCODE_LIMIT 65536U
#define EFI_HII_IFR_STRING_LIMIT 4096U
#define EFI_HII_IFR_EXPR_LIMIT 4096U
#define EFI_HII_IFR_CONDITION_LIMIT 4096U
#define EFI_HII_IFR_DEFAULT_LIMIT 64U
#define EFI_HII_IFR_OPTION_LIMIT 4096U

typedef enum efi_hii_varstore_kind{
	EFI_HII_VARSTORE_BUFFER,
	EFI_HII_VARSTORE_NAME_VALUE,
	EFI_HII_VARSTORE_EFI,
}efi_hii_varstore_kind;

typedef struct efi_hii_ifr_store{
	list node;
	efi_hii_varstore_kind kind;
	efi_varstore_id id;
	efi_guid guid;
	uint16_t size;
	uint32_t attributes;
	char16*name;
	uint8_t*data;
	bool loaded;
}efi_hii_ifr_store;

typedef struct efi_hii_ifr_expr{
	list node;
	uint8_t opcode;
	uint8_t format;
	uint16_t id;
	uint16_t id2;
	uint16_t varstore;
	uint16_t var_info;
	uint8_t var_type;
	uint64_t value;
	uint16_t*values;
	size_t value_count;
	char16*text;
	size_t units;
	list*children;
}efi_hii_ifr_expr;

typedef enum efi_hii_ifr_condition_kind{
	EFI_HII_IFR_SUPPRESS,
	EFI_HII_IFR_GRAY_OUT,
	EFI_HII_IFR_DISABLE,
	EFI_HII_IFR_INCONSISTENT,
	EFI_HII_IFR_NO_SUBMIT,
	EFI_HII_IFR_WARNING,
}efi_hii_ifr_condition_kind;

typedef struct efi_hii_ifr_condition{
	list node;
	efi_hii_ifr_condition_kind kind;
	efi_string_id error;
	uint8_t timeout;
	efi_hii_ifr_expr*expr;
}efi_hii_ifr_condition;

typedef struct efi_hii_ifr_default{
	list node;
	uint16_t id;
	uint8_t type;
	efi_ifr_type_value value;
	char16*text;
	size_t units;
	uint8_t*buffer;
	size_t buffer_size;
	efi_hii_ifr_expr*expr;
}efi_hii_ifr_default;

typedef struct efi_hii_ifr_rule{
	list node;
	uint8_t id;
	efi_hii_ifr_expr*expr;
}efi_hii_ifr_rule;

typedef struct efi_hii_ifr_form{
	list node;
	efi_form_id id;
	efi_string_id title;
	list*questions;
	list*conditions;
}efi_hii_ifr_form;

typedef struct efi_hii_ifr_option{
	list node;
	efi_string_id title;
	uint8_t flags;
	uint8_t type;
	efi_ifr_type_value value;
	list*conditions;
}efi_hii_ifr_option;

typedef struct efi_hii_ifr_question{
	list node;
	efi_ifr_opcode opcode;
	efi_string_id title;
	efi_string_id help;
	efi_question_id id;
	efi_varstore_id store;
	uint16_t offset;
	uint16_t width;
	uint8_t flags;
	uint64_t minimum;
	uint64_t maximum;
	uint64_t step;
	uint64_t default_value;
	uint16_t min_units;
	uint16_t max_units;
	uint8_t extra_flags;
	uint16_t navigation;
	efi_question_id navigation_question;
	efi_guid navigation_set;
	bool navigation_set_valid;
	bool has_default;
	bool changed;
	bool name_value;
	uint64_t revision;
	efi_ifr_type_value value;
	list*options;
	list*defaults;
	list*conditions;
	char16*var_name;
	char16*text;
	efi_string_id browser_token;
	uint8_t*buffer;
	size_t buffer_size;
}efi_hii_ifr_question;

typedef struct efi_hii_ifr_set{
	list node;
	uintn_t driver;
	uintn_t hii_handle;
	efi_guid guid;
	efi_string_id title;
	efi_string_id help;
	efi_guid classes[3];
	unsigned class_count;
	list*stores;
	list*forms;
	list*rules;
}efi_hii_ifr_set;

typedef struct efi_hii_ifr{
	list*sets;
	size_t metadata;
	size_t opcodes;
}efi_hii_ifr;

typedef struct efi_hii_ifr_value{
	uint8_t type;
	bool owned;
	uint64_t number;
	char16*text;
	size_t units;
}efi_hii_ifr_value;

typedef enum efi_hii_ifr_display_state{
	EFI_HII_IFR_DISPLAY_NORMAL,
	EFI_HII_IFR_DISPLAY_GRAY_OUT,
	EFI_HII_IFR_DISPLAY_SUPPRESS,
	EFI_HII_IFR_DISPLAY_DISABLE,
}efi_hii_ifr_display_state;

typedef struct efi_hii_ifr_eval{
	const efi_hii_ifr_set*set;
	const efi_hii_ifr_form*form;
	const efi_hii_ifr_question*current;
	unsigned depth;
	unsigned budget;
}efi_hii_ifr_eval;

extern efi_status efi_hii_ifr_parse(const uint8_t*bytes,size_t size,efi_hii_ifr*ifr);
extern void efi_hii_ifr_free(efi_hii_ifr*ifr);
extern efi_hii_ifr_store*efi_hii_ifr_store_find(const efi_hii_ifr_set*set,efi_varstore_id id);
extern efi_hii_ifr_question*efi_hii_ifr_question_find(const efi_hii_ifr_set*set,efi_question_id id);
extern efi_hii_ifr_question*efi_hii_ifr_question_find_any(const efi_hii_ifr*ifr,efi_question_id id);
extern bool efi_hii_ifr_expr_eval(efi_hii_ifr_eval*eval,const efi_hii_ifr_expr*expr,efi_hii_ifr_value*value);
extern void efi_hii_ifr_value_free(efi_hii_ifr_value*value);
extern efi_hii_ifr_display_state efi_hii_ifr_question_state(
	efi_hii_ifr_eval*eval,const efi_hii_ifr_question*question
);
extern efi_status efi_hii_ifr_question_problem(
	efi_hii_ifr_eval*eval,const efi_hii_ifr_question*question,bool submit
);
extern efi_status efi_hii_ifr_form_problem(efi_hii_ifr_eval*eval,const efi_hii_ifr_form*form,bool submit);

#endif
