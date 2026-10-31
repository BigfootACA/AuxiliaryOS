/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"backend-private.h"
#include<string.h>

const of_backend_driver*of_backend_find(of_backend backend){
	FOREACH_INITDATA(INITDATA_OF_BACKEND,item){
		const of_backend_driver*driver=item.data->value;
		if(driver->backend==backend)return driver;
	}
	return NULL;
}

const of_backend_driver*of_backend_find_name(const char*name){
	if(!name)return NULL;
	FOREACH_INITDATA(INITDATA_OF_BACKEND,item){
		const of_backend_driver*driver=item.data->value;
		if(!strcmp(driver->name,name))return driver;
	}
	return NULL;
}
