/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _USER_INITDATA_H
#define _USER_INITDATA_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>

typedef enum user_initdata_type{
	USER_INITDATA_NET_APPLET=0x20000001,
	USER_INITDATA_SCRIPT_BACKEND,
	USER_INITDATA_SCRIPT_API,
	USER_INITDATA_HTTPD_API,
	USER_INITDATA_CORO_POLLER,
	USER_INITDATA_TEST_PROVIDER,
	USER_INITDATA_PKGD_APP,
}user_initdata_type;

typedef struct user_initdata_item{
	uint32_t type;
	const void*value;
}user_initdata_item;

#define USER_INITDATA(_name,_type,_value) const cdecl_attr(section("user_initdata"),used,aligned(sizeof(void*))) \
	user_initdata_item _user_initdata_##_name={.type=_type,.value=(const void*)(_value)}

extern const user_initdata_item __start_user_initdata[] cdecl_attr(__weak__,visibility("hidden"));
extern const user_initdata_item __stop_user_initdata[] cdecl_attr(__weak__,visibility("hidden"));

static inline size_t user_initdata_count(void){
	if(!__start_user_initdata||!__stop_user_initdata)return 0;
	return (size_t)(__stop_user_initdata-__start_user_initdata);
}

static inline const user_initdata_item*user_initdata_at(size_t index){
	if(index>=user_initdata_count())return NULL;
	return &__start_user_initdata[index];
}

#define USER_INITDATA_FOREACH(_type,_item)for(\
	const user_initdata_item*(_item)=user_initdata_at(0);(_item);\
	(_item)=user_initdata_at((size_t)((_item)-__start_user_initdata)+1U)\
)if((_item)->type==(_type))

#endif
