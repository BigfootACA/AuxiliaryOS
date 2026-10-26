/* SPDX-License-Identifier: LGPL-3.0-or-later */

__thread int tls_plugin_state=1;

int tls_plugin_value(void){
	return tls_plugin_state;
}
