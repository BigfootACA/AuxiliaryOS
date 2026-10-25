/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<string.h>

void explicit_bzero(void*data,size_t size){
	volatile unsigned char*p=data;
	while(size--)*p++=0;
}
