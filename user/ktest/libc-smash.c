/* SPDX-License-Identifier: LGPL-3.0-or-later */
// built with the stack protector, unlike the other tests: an overrun here has to be caught
#include<stdlib.h>

__attribute__((noinline)) void libc_smash_stack(size_t length){
	char buffer[16];
	volatile char*at=buffer;
	for(size_t i=0;i<length;i++)at[i]='A';
}
