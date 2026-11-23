/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_CORE_BOARD_NAME_H
#define KERNEL_CORE_BOARD_NAME_H
#include<ctype.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>

#define BOARD_NAME_MAX 2048U

static inline bool board_name_char(char c){
	return isalnum((unsigned char)c)||c==','||c=='.'||c=='_'||c=='+'||c=='-';
}

static inline int board_name_check(const char*name,size_t length,size_t max){
	if(!name||!length)return ENODATA;
	if(length>=max)return E2BIG;
	for(size_t i=0;i<length;i++)if(!board_name_char(name[i]))return EINVAL;
	return 0;
}

static inline const char*board_name_reason(int error){
	switch(error){
		case ENODATA:return "empty";
		case E2BIG:return "overlong";
		case EEXIST:return "duplicate";
		case EINVAL:return "invalid char";
		case EOVERFLOW:return "command line truncated";
		default:return "rejected";
	}
}
#endif
