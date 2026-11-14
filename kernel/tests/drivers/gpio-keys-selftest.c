/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "gpio-keys-test"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/interaction/input/button/gpio-keys.h"

#define GPIO_KEYS_TEST_COUNT 40U
#define GPIO_KEYS_TEST_FDT_SIZE 8192U

static int gpio_keys_build_tree(void*tree,int*parent){
	char name[32];
	int child,root,r;
	if((r=fdt_create_empty_tree(tree,GPIO_KEYS_TEST_FDT_SIZE))<0)return r;
	root=of_path_offset(tree,"/");
	if(root<0)return root;
	if((*parent=fdt_add_subnode(tree,root,"gpio-keys"))<0)return *parent;
	for(unsigned i=0;i<GPIO_KEYS_TEST_COUNT;i++){
		snprintf(name,sizeof(name),"key@%u",i);
		if((child=fdt_add_subnode(tree,*parent,name))<0)return child;
	}
	if((child=fdt_add_subnode(tree,*parent,"disabled-key"))<0)return child;
	return fdt_setprop_string(tree,child,"status","disabled");
}

static int gpio_keys_selftest(void){
	gpio_key_debounce_state state={0};
	uint8_t*tree;
	unsigned count,remaining;
	bool changed;
	int parent,r;
	if(!(tree=malloc(GPIO_KEYS_TEST_FDT_SIZE)))return ENOMEM;
	if((r=gpio_keys_build_tree(tree,&parent))<0){
		log_error("gpio-keys fixture creation failed: %s",fdt_strerror(r));
		free(tree);
		return EIO;
	}
	if((r=gpio_keys_count_enabled(tree,parent,&count))!=0||count!=GPIO_KEYS_TEST_COUNT){
		log_error("gpio-keys enabled child count mismatch: %u",r?0U:count);
		free(tree);
		return EIO;
	}
	free(tree);
	remaining=gpio_key_debounce_update(&state,true,100U,20U,&changed);
	if(changed||remaining!=20U||state.state){
		log_error("gpio-keys debounce accepted the initial edge early");
		return EIO;
	}
	remaining=gpio_key_debounce_update(&state,false,108U,20U,&changed);
	if(changed||remaining!=UINT_MAX||state.state){
		log_error("gpio-keys debounce reported a bounced edge");
		return EIO;
	}
	remaining=gpio_key_debounce_update(&state,true,110U,20U,&changed);
	if(changed||remaining!=20U||state.state){
		log_error("gpio-keys debounce did not restart after a bounce");
		return EIO;
	}
	remaining=gpio_key_debounce_update(&state,true,130U,20U,&changed);
	if(!changed||remaining!=UINT_MAX||!state.state){
		log_error("gpio-keys debounce did not commit a stable edge");
		return EIO;
	}
	log_info("gpio-keys self-test: dynamic count and debounce passed");
	return 0;
}

REGISTER_DRIVER_SELFTEST(gpio_keys,"gpio-keys","GPIO keys self test",gpio_keys_selftest,SELFTEST_DEFAULT);
