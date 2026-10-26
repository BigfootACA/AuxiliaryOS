/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_TESTS_HOST_CONF_H
#define AUXILIARYOS_TESTS_HOST_CONF_H

#include<stddef.h>

#define CONF_FLAT_TEXT_MAX 16384U
#define CONF_FLAT_KEY_MAX 64U
#define CONF_FLAT_VALUE_MAX 512U

typedef struct conf_flat_field{
	char key[CONF_FLAT_KEY_MAX];
	char value[CONF_FLAT_VALUE_MAX];
}conf_flat_field;

extern int conf_parse_flat(
	const char*text,size_t length,conf_flat_field*fields,size_t capacity,
	size_t*count
);

#endif
