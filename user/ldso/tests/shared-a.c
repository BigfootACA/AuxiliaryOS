/* SPDX-License-Identifier: LGPL-3.0-or-later */

extern int shared_dep_value(void);

int shared_a_value(void){
	return shared_dep_value()+1;
}
