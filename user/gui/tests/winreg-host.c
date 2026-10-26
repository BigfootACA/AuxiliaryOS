/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"winreg-host.h"
#include<string.h>

size_t strlcpy(char*destination,const char*source,size_t size){
	size_t length=strlen(source);
	if(size){
		size_t copied=length<size-1?length:size-1;
		memcpy(destination,source,copied),destination[copied]=0;
	}
	return length;
}
