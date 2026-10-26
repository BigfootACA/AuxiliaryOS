/* SPDX-License-Identifier: LGPL-3.0-or-later */

extern int leaf_value(void);

int mid_value(void){
	return leaf_value()+1;
}
