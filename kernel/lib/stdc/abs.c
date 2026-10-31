/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<stdlib.h>

int abs(int value){
	return value<0?-value:value;
}

long labs(long value){
	return value<0?-value:value;
}
