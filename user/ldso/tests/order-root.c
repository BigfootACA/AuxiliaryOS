/* SPDX-License-Identifier: LGPL-3.0-or-later */

extern int order_first_marker(void);
extern int order_second_marker(void);
extern int order_value(void);

int order_root_value(void){
	return order_value()+order_first_marker()+order_second_marker();
}
