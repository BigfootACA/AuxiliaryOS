/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_REGISTRY_EDITOR_VALUE_H
#define AUXILIARYOS_USER_REGISTRY_EDITOR_VALUE_H

#include"../regedit/regedit.h"

typedef enum registry_number_base{
	REGISTRY_BASE_OCTAL,
	REGISTRY_BASE_DECIMAL,
	REGISTRY_BASE_HEXADECIMAL,
}registry_number_base;

/* Value editing shared by the LVGL and the XML registry editors. */
extern bool registry_numeric_type(hive_type type);
extern int registry_base_value(registry_number_base base);
extern int registry_parse_number(const char*text,int base,uint64_t*value);
extern char*registry_number_text(
	uint64_t value,registry_number_base base,bool wide
);
extern char*registry_binary_text(const void*data,size_t length);
extern char*registry_value_edit_text(
	hive_h*hive,hive_value_h value,hive_type type,registry_number_base base
);
extern void registry_value_summary(
	hive_h*hive,hive_value_h value,hive_type type,
	char*text,size_t size
);
extern int registry_value_write(
	regedit_hive*hive,const char*path,const char*name,
	hive_type type,registry_number_base base,const char*text
);
/*
 * Store an edited value in the opened hive, without committing it. A null
 * old_name creates a value, a null text keeps the stored bytes (a rename).
 */
extern int registry_value_store(
	regedit_hive*hive,const char*path,const char*old_name,const char*name,
	hive_type type,registry_number_base base,const char*text
);
/* Whether saving the edit text of a value gives back the same bytes. */
extern bool registry_value_editable(
	const char*file,const char*path,const char*name,registry_number_base base
);

#endif
