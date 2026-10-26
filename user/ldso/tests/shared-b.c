/* SPDX-License-Identifier: LGPL-3.0-or-later */

extern int shared_dep_value(void);

int shared_b_value(void){
	return shared_dep_value()+2;
}
