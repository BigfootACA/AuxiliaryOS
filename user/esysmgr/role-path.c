/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdbool.h>
#include<string.h>
#include"esysmgr.h"

bool service_role_path_valid(const char *source,const char *name){
	static const char prefix[]="/kifs/etc/esysmgr/units/";
	size_t prefix_len=sizeof(prefix)-1,name_len,suffix_len;

	if(!source||!name||!*name||strncmp(source,prefix,prefix_len))
		return false;
	name_len=strlen(name);
	suffix_len=strlen(".yaml");
	return strlen(source+prefix_len)==name_len+suffix_len &&
		!strncmp(source+prefix_len,name,name_len) &&
		!strcmp(source+prefix_len+name_len,".yaml");
}
