/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_SETTINGS_ERRORS_H
#define AUXILIARYOS_USER_SETTINGS_ERRORS_H

#include<stddef.h>
#include<stdint.h>

extern const char*settings_error_reason(int error);
extern void settings_error_text(char*out,size_t size,int error);
extern void settings_error_message(
	char*out,size_t size,const char*operation,int error
);

#endif
