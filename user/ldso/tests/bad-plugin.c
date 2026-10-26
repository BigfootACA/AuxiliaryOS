/* SPDX-License-Identifier: LGPL-3.0-or-later */

extern int dep_value(void);
extern int dlopen_missing_symbol(void);

int bad_plugin_value(void){
	return dep_value()+dlopen_missing_symbol();
}
