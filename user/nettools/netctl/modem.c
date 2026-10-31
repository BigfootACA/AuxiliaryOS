/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"../nettools.h"
#include"netctl.h"

static int modems(int bus,cJSON**out){
	cJSON*root=NULL;
	int r;
	if((r=netctl_snapshot(bus,&root)))return r;
	*out=cJSON_DetachItemFromObjectCaseSensitive(root,"modems");
	cJSON_Delete(root);
	if(!cJSON_IsArray(*out)){
		cJSON_Delete(*out);
		*out=cJSON_CreateArray();
	}
	return *out?0:ENOMEM;
}

int netctl_modem(int bus,const netctl_options*options,int argc,char**argv){
	cJSON*list=NULL;
	int r=0;
	if(argc<1)return EINVAL;
	if(!strcmp(argv[0],"list")&&argc==1){
		if(!(r=modems(bus,&list)))netctl_output(options,list);
		cJSON_Delete(list);
		return r;
	}
	if(argc==2&&!strcmp(argv[1],"show")){
		cJSON*found=NULL;
		if((r=modems(bus,&list)))return r;
		for(cJSON*item=list->child;item;item=item->next)
			if(!strcmp(net_json_string(item,"id",""),argv[0])){
				found=item;
				break;
			}
		if(!found)r=ENOENT;
		else netctl_output(options,found);
		cJSON_Delete(list);
		return r;
	}
	return EOPNOTSUPP;
}
