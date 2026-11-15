/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_IFR_H
#define EFI_IFR_H

#include"efi_hii.h"
#include<efi/protocols/hii_browser_types.h>

typedef enum efi_ifr_opcode{
	EFI_IFR_FORM_OP=0x01,
	EFI_IFR_SUBTITLE_OP,
	EFI_IFR_TEXT_OP,
	EFI_IFR_IMAGE_OP,
	EFI_IFR_ONE_OF_OP,
	EFI_IFR_CHECKBOX_OP,
	EFI_IFR_NUMERIC_OP,
	EFI_IFR_PASSWORD_OP,
	EFI_IFR_ONE_OF_OPTION_OP,
	EFI_IFR_SUPPRESS_IF_OP,
	EFI_IFR_LOCKED_OP,
	EFI_IFR_ACTION_OP,
	EFI_IFR_RESET_BUTTON_OP,
	EFI_IFR_FORM_SET_OP,
	EFI_IFR_REF_OP,
	EFI_IFR_NO_SUBMIT_IF_OP,
	EFI_IFR_INCONSISTENT_IF_OP,
	EFI_IFR_EQ_ID_VAL_OP,
	EFI_IFR_EQ_ID_ID_OP,
	EFI_IFR_EQ_ID_VAL_LIST_OP,
	EFI_IFR_AND_OP,
	EFI_IFR_OR_OP,
	EFI_IFR_NOT_OP,
	EFI_IFR_RULE_OP,
	EFI_IFR_GRAY_OUT_IF_OP,
	EFI_IFR_DATE_OP,
	EFI_IFR_TIME_OP,
	EFI_IFR_STRING_OP,
	EFI_IFR_REFRESH_OP,
	EFI_IFR_DISABLE_IF_OP,
	EFI_IFR_ANIMATION_OP,
	EFI_IFR_TO_LOWER_OP,
	EFI_IFR_TO_UPPER_OP,
	EFI_IFR_MAP_OP,
	EFI_IFR_ORDERED_LIST_OP,
	EFI_IFR_VARSTORE_OP,
	EFI_IFR_VARSTORE_NAME_VALUE_OP,
	EFI_IFR_VARSTORE_EFI_OP,
	EFI_IFR_VARSTORE_DEVICE_OP,
	EFI_IFR_VERSION_OP,
	EFI_IFR_END_OP,
	EFI_IFR_MATCH_OP,
	EFI_IFR_GET_OP,
	EFI_IFR_SET_OP,
	EFI_IFR_READ_OP,
	EFI_IFR_WRITE_OP,
	EFI_IFR_EQUAL_OP,
	EFI_IFR_NOT_EQUAL_OP,
	EFI_IFR_GREATER_THAN_OP,
	EFI_IFR_GREATER_EQUAL_OP,
	EFI_IFR_LESS_THAN_OP,
	EFI_IFR_LESS_EQUAL_OP,
	EFI_IFR_BITWISE_AND_OP,
	EFI_IFR_BITWISE_OR_OP,
	EFI_IFR_BITWISE_NOT_OP,
	EFI_IFR_SHIFT_LEFT_OP,
	EFI_IFR_SHIFT_RIGHT_OP,
	EFI_IFR_ADD_OP,
	EFI_IFR_SUBTRACT_OP,
	EFI_IFR_MULTIPLY_OP,
	EFI_IFR_DIVIDE_OP,
	EFI_IFR_MODULO_OP,
	EFI_IFR_RULE_REF_OP,
	EFI_IFR_QUESTION_REF1_OP,
	EFI_IFR_QUESTION_REF2_OP,
	EFI_IFR_UINT8_OP,
	EFI_IFR_UINT16_OP,
	EFI_IFR_UINT32_OP,
	EFI_IFR_UINT64_OP,
	EFI_IFR_TRUE_OP,
	EFI_IFR_FALSE_OP,
	EFI_IFR_TO_UINT_OP,
	EFI_IFR_TO_STRING_OP,
	EFI_IFR_TO_BOOLEAN_OP,
	EFI_IFR_MID_OP,
	EFI_IFR_FIND_OP,
	EFI_IFR_TOKEN_OP,
	EFI_IFR_STRING_REF1_OP,
	EFI_IFR_STRING_REF2_OP,
	EFI_IFR_CONDITIONAL_OP,
	EFI_IFR_QUESTION_REF3_OP,
	EFI_IFR_ZERO_OP,
	EFI_IFR_ONE_OP,
	EFI_IFR_ONES_OP,
	EFI_IFR_UNDEFINED_OP,
	EFI_IFR_LENGTH_OP,
	EFI_IFR_DUP_OP,
	EFI_IFR_THIS_OP,
	EFI_IFR_SPAN_OP,
	EFI_IFR_VALUE_OP,
	EFI_IFR_DEFAULT_OP,
	EFI_IFR_DEFAULTSTORE_OP,
	EFI_IFR_FORM_MAP_OP,
	EFI_IFR_CATENATE_OP,
	EFI_IFR_GUID_OP,
	EFI_IFR_SECURITY_OP,
	EFI_IFR_MODAL_TAG_OP,
	EFI_IFR_REFRESH_ID_OP,
	EFI_IFR_WARNING_IF_OP,
	EFI_IFR_MATCH2_OP,
}efi_ifr_opcode;

typedef struct efi_ifr_statement_header{
	efi_string_id prompt;
	efi_string_id help;
}cdecl_attr_packed efi_ifr_statement_header;

typedef struct efi_ifr_op_header{
	uint8_t opcode;
	uint8_t length:7;
	uint8_t scope:1;
}cdecl_attr_packed efi_ifr_op_header;

typedef struct efi_ifr_form_set{
	efi_ifr_op_header header;
	uint8_t guid[sizeof(efi_guid)];
	efi_string_id title;
	efi_string_id help;
	uint8_t flags;
	efi_guid classes[];
}cdecl_attr_packed efi_ifr_form_set;

typedef struct efi_ifr_form{
	efi_ifr_op_header header;
	efi_form_id id;
	efi_string_id title;
}cdecl_attr_packed efi_ifr_form;

typedef struct efi_ifr_varstore{
	efi_ifr_op_header header;
	uint8_t guid[sizeof(efi_guid)];
	efi_varstore_id id;
	uint16_t size;
	uint8_t name[];
}cdecl_attr_packed efi_ifr_varstore;

typedef struct efi_ifr_varstore_efi{
	efi_ifr_op_header header;
	efi_varstore_id id;
	efi_guid guid;
	uint32_t attributes;
	uint16_t size;
	uint8_t name[];
}cdecl_attr_packed efi_ifr_varstore_efi;

typedef struct efi_ifr_varstore_name_value{
	efi_ifr_op_header header;
	efi_varstore_id id;
	efi_guid guid;
}cdecl_attr_packed efi_ifr_varstore_name_value;

typedef struct efi_ifr_question_header{
	struct{
		efi_string_id prompt;
		efi_string_id help;
	}header;
	efi_question_id question_id;
	efi_varstore_id varstore_id;
	union{
		efi_string_id var_name;
		uint16_t var_offset;
	}varstore_info;
	uint8_t flags;
}cdecl_attr_packed efi_ifr_question_header;

typedef union efi_ifr_numeric_data{
	struct{uint8_t minimum,maximum,step;}cdecl_attr_packed u8;
	struct{uint16_t minimum,maximum,step;}cdecl_attr_packed u16;
	struct{uint32_t minimum,maximum,step;}cdecl_attr_packed u32;
	struct{uint64_t minimum,maximum,step;}cdecl_attr_packed u64;
	uint64_t data[3];
}cdecl_attr_packed efi_ifr_numeric_data;

typedef struct efi_ifr_numeric{
	efi_ifr_op_header header;
	efi_ifr_question_header question;
	uint8_t flags;
	efi_ifr_numeric_data data;
}cdecl_attr_packed efi_ifr_numeric;

typedef struct efi_ifr_one_of{
	efi_ifr_op_header header;
	efi_ifr_question_header question;
	uint8_t flags;
	efi_ifr_numeric_data data;
}cdecl_attr_packed efi_ifr_one_of;

typedef struct efi_ifr_one_of_option{
	efi_ifr_op_header header;
	efi_string_id option;
	uint8_t flags;
	uint8_t type;
	efi_ifr_type_value value;
}cdecl_attr_packed efi_ifr_one_of_option;

typedef struct efi_ifr_default{
	efi_ifr_op_header header;
	uint16_t default_id;
	uint8_t type;
	efi_ifr_type_value value;
}cdecl_attr_packed efi_ifr_default;

typedef struct efi_ifr_string{
	efi_ifr_op_header header;
	efi_ifr_question_header question;
	uint8_t minimum;
	uint8_t maximum;
	uint8_t flags;
}cdecl_attr_packed efi_ifr_string;

typedef struct efi_ifr_password{
	efi_ifr_op_header header;
	efi_ifr_question_header question;
	uint16_t minimum;
	uint16_t maximum;
}cdecl_attr_packed efi_ifr_password;

typedef struct efi_ifr_ref{
	efi_ifr_op_header header;
	efi_ifr_question_header question;
	efi_form_id form_id;
}cdecl_attr_packed efi_ifr_ref;

typedef struct efi_ifr_action{
	efi_ifr_op_header header;
	efi_ifr_question_header question;
	efi_string_id question_config;
}cdecl_attr_packed efi_ifr_action;

#define EFI_IFR_NUMERIC_SIZE 0x03
#define EFI_IFR_NUMERIC_SIZE_1 0x00
#define EFI_IFR_NUMERIC_SIZE_2 0x01
#define EFI_IFR_NUMERIC_SIZE_4 0x02
#define EFI_IFR_NUMERIC_SIZE_8 0x03

#define EFI_IFR_CHECKBOX_DEFAULT 0x01
#define EFI_IFR_OPTION_DEFAULT 0x10
#define EFI_IFR_OPTION_DEFAULT_MFG 0x20

#define EFI_IFR_FLAG_READ_ONLY 0x01
#define EFI_IFR_FLAG_CALLBACK 0x04
#define EFI_IFR_FLAG_RESET_REQUIRED 0x10
#define EFI_IFR_FLAG_RECONNECT_REQUIRED 0x40
#define EFI_IFR_FLAG_OPTIONS_ONLY 0x80

#define EFI_IFR_TYPE_NUM_SIZE_8 0x00
#define EFI_IFR_TYPE_NUM_SIZE_16 0x01
#define EFI_IFR_TYPE_NUM_SIZE_32 0x02
#define EFI_IFR_TYPE_NUM_SIZE_64 0x03
#define EFI_IFR_TYPE_BOOLEAN 0x04
#define EFI_IFR_TYPE_TIME 0x05
#define EFI_IFR_TYPE_DATE 0x06
#define EFI_IFR_TYPE_STRING 0x07
#define EFI_IFR_TYPE_OTHER 0x08
#define EFI_IFR_TYPE_UNDEFINED 0x09
#define EFI_IFR_TYPE_ACTION 0x0A
#define EFI_IFR_TYPE_BUFFER 0x0B
#define EFI_IFR_TYPE_REF 0x0C

static_assert(sizeof(efi_ifr_op_header)==2,"IFR opcode header ABI mismatch");
static_assert(sizeof(efi_ifr_form_set)==23,"IFR formset ABI mismatch");
static_assert(sizeof(efi_ifr_form)==6,"IFR form ABI mismatch");
static_assert(offsetof(efi_ifr_varstore,name)==22,"IFR buffer varstore ABI mismatch");
static_assert(offsetof(efi_ifr_varstore_efi,name)==26,"IFR EFI varstore ABI mismatch");
static_assert(sizeof(efi_ifr_varstore_name_value)==20,"IFR name-value varstore ABI mismatch");
static_assert(sizeof(efi_ifr_question_header)==11,"IFR question header ABI mismatch");
static_assert(sizeof(efi_ifr_numeric_data)==24,"IFR numeric data ABI mismatch");
static_assert(sizeof(efi_ifr_numeric)==38,"IFR numeric ABI mismatch");
static_assert(sizeof(efi_ifr_one_of)==38,"IFR one-of ABI mismatch");
static_assert(sizeof(efi_ifr_one_of_option)==28,"IFR option ABI mismatch");
static_assert(sizeof(efi_ifr_default)==27,"IFR default ABI mismatch");
static_assert(sizeof(efi_ifr_string)==16,"IFR string ABI mismatch");
static_assert(sizeof(efi_ifr_password)==17,"IFR password ABI mismatch");
static_assert(sizeof(efi_ifr_ref)==15,"IFR ref ABI mismatch");
static_assert(sizeof(efi_ifr_action)==15,"IFR action ABI mismatch");

#endif
