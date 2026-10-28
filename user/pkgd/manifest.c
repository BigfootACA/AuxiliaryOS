/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<pkgd/manifest.h>
#include<cJSON.h>
#include<mxml.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>

static bool key_allowed(const char*name,const char*const*keys,size_t count){
	for(size_t i=0;i<count;i++)if(!strcmp(name,keys[i]))return true;
	return false;
}

static int object_keys(const cJSON*object,const char*const*keys,size_t count){
	const cJSON*item;
	if(!cJSON_IsObject(object)){errno=EINVAL;return -1;}
	for(item=object->child;item;item=item->next)
		if(!key_allowed(item->string,keys,count)){errno=EINVAL;return -1;}
	return 0;
}

static int array_strings(const cJSON*array,char*out,size_t size,size_t*count){
	const cJSON*item;size_t used=0;
	if(!cJSON_IsArray(array)){errno=EINVAL;return -1;}
	for(item=array->child;item;item=item->next){
		const char*text;
		if(used>=PKGD_ACTIVITY_MAX||!cJSON_IsString(item)||
		   !(text=cJSON_GetStringValue(item))||!text[0]||
		   strlen(text)>=size||!pkgd_path_valid(text)){errno=EINVAL;return -1;}
		for(size_t i=0;i<used;i++)if(!strcmp(out+i*size,text)){errno=EEXIST;return -1;}
		strcpy(out+used*size,text);used++;
	}
	*count=used;return 0;
}

static int copy_string(char*out,size_t size,const cJSON*value,bool required){
	const char*text;
	if(!value&&!required){out[0]=0;return 0;}
	if(!value||!cJSON_IsString(value)||!(text=cJSON_GetStringValue(value))){errno=EINVAL;return -1;}
	if((!text[0]&&required)||strlen(text)>=size){errno=EINVAL;return -1;}
	strcpy(out,text);return 0;
}

static bool integer_value(const cJSON*value,int64_t minimum,int64_t maximum,int64_t*out){
	double number;
	if(!cJSON_IsNumber(value))return false;
	number=cJSON_GetNumberValue(value);
	if(number<(double)minimum||number>(double)maximum||number!=(double)(int64_t)number)return false;
	*out=(int64_t)number;return true;
}

bool pkgd_path_valid(const char*path){
	const char*part,*slash;
	size_t depth=0;
	if(!path||path[0]!='/'||!path[1]||strlen(path)>=PKGD_PATH_MAX)return false;
	for(part=path+1;*part;part=slash+1){
		size_t length;
		slash=strchr(part,'/');
		length=slash?(size_t)(slash-part):strlen(part);
		if(!length||length>64||++depth>PKGD_PATH_DEPTH_MAX)return false;
		if((length==1&&part[0]=='.')||
		   (length==2&&part[0]=='.'&&part[1]=='.'))return false;
		for(size_t i=0;i<length;i++)
			if((unsigned char)part[i]<' '||part[i]=='\\')return false;
		if(!slash)break;
		if(!slash[1])return false;
	}
	return true;
}

bool pkgd_identifier_valid(const char*text){
	size_t length;
	if(!text||!(length=strlen(text))||length>=PKGD_ACTIVITY_ID_MAX)return false;
	for(size_t i=0;i<length;i++){
		unsigned char c=(unsigned char)text[i];
		if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='_'||c=='-')continue;
		return false;
	}
	return true;
}

static int parse_config(pkgd_config*out,const cJSON*object,const char*id){
	static const char*const keys[]={"type","entry","launcher","activities"};
	const cJSON*type,*entry,*launcher,*array;
	const char*name;
	size_t index;
	if(object_keys(object,keys,sizeof(keys)/sizeof(keys[0]))<0)return -1;
	if(!(type=cJSON_GetObjectItem(object,"type"))||!cJSON_IsString(type)||
	   !(name=cJSON_GetStringValue(type))){errno=EINVAL;return -1;}
	if(!strcmp(name,"app")||!strcmp(name,"application"))out->type=PKGD_CONFIG_APP;
	else if(!strcmp(name,"icon-theme")||!strcmp(name,"icon"))out->type=PKGD_CONFIG_ICON_THEME;
	else if(!strcmp(name,"theme"))out->type=PKGD_CONFIG_THEME;
	else{errno=EINVAL;return -1;}
	entry=cJSON_GetObjectItem(object,"entry");
	if(copy_string(out->entry,sizeof(out->entry),entry,out->type!=PKGD_CONFIG_APP)<0)return -1;
	if(out->entry[0]&&!pkgd_path_valid(out->entry)){errno=EINVAL;return -1;}
	launcher=cJSON_GetObjectItem(object,"launcher");
	if(out->type==PKGD_CONFIG_APP){
		size_t id_length=strlen(id);
		char expected[PKGD_PATH_MAX];
		if(copy_string(out->launcher,sizeof(out->launcher),launcher,true)<0||
		   !pkgd_identifier_valid(out->launcher)||strncmp(out->launcher,id,id_length)||
		   out->launcher[id_length]!='.'){errno=EINVAL;return -1;}
		array=cJSON_GetObjectItem(object,"activities");
		if(array_strings(array,out->activities[0],sizeof(out->activities[0]),&index)<0||
		   !index){errno=EINVAL;return -1;}
		out->activity_count=index;
		if(snprintf(expected,sizeof(expected),"/apps/%s.xml",out->launcher+id_length+1)>=(int)sizeof(expected)){
			errno=EINVAL;return -1;
		}
		for(size_t i=0;i<index;i++)if(!strcmp(out->activities[i],expected))return 0;
		errno=EINVAL;return -1;
	}
	return 0;
}

int pkgd_manifest_validate_paths(const pkgd_manifest*manifest){
	if(!manifest||!pkgd_identifier_valid(manifest->id)||!pkgd_path_valid(manifest->icon)){
		errno=EINVAL;return -1;
	}
	for(size_t i=0;i<manifest->config_count;i++){
		const pkgd_config*config=manifest->configs+i;
		if(config->entry[0]&&!pkgd_path_valid(config->entry)){errno=EINVAL;return -1;}
		if(config->type==PKGD_CONFIG_APP){
			for(size_t j=0;j<config->activity_count;j++)
				if(!pkgd_path_valid(config->activities[j])){errno=EINVAL;return -1;}
		}
	}
	return 0;
}

const char*pkgd_config_type_name(pkgd_config_type type){
	switch(type){
	case PKGD_CONFIG_APP:return "app";
	case PKGD_CONFIG_ICON_THEME:return "icon-theme";
	case PKGD_CONFIG_THEME:return "theme";
	default:return "none";
	}
}

int pkgd_manifest_parse(pkgd_manifest*out,const char*json,size_t length){
	static const char*const root_keys[]={"version","info","configs"};
	static const char*const info_keys[]={"id","name","version","code","author","description","url","icon"};
	cJSON*root,*info,*configs;
	int64_t version,code;size_t config_count;
	if(!out||!json||!length){errno=EINVAL;return -1;}
	memset(out,0,sizeof(*out));
	root=cJSON_ParseWithLength(json,length);
	if(!root){errno=EINVAL;return -1;}
	info=cJSON_GetObjectItem(root,"info"),configs=cJSON_GetObjectItem(root,"configs");
	if(object_keys(root,root_keys,sizeof(root_keys)/sizeof(root_keys[0]))<0||
	   object_keys(info,info_keys,sizeof(info_keys)/sizeof(info_keys[0]))<0||
	   !integer_value(cJSON_GetObjectItem(root,"version"),PKGD_MANIFEST_VERSION,PKGD_MANIFEST_VERSION,&version)||
	   !integer_value(cJSON_GetObjectItem(info,"code"),1,INT32_MAX,&code)){errno=EINVAL;goto fail;}
	out->version=(int)version,out->code=(int)code;
	if(copy_string(out->id,sizeof(out->id),cJSON_GetObjectItem(info,"id"),true)<0||
	   copy_string(out->name,sizeof(out->name),cJSON_GetObjectItem(info,"name"),false)<0||
	   copy_string(out->version_text,sizeof(out->version_text),cJSON_GetObjectItem(info,"version"),false)<0||
	   copy_string(out->author,sizeof(out->author),cJSON_GetObjectItem(info,"author"),false)<0||
	   copy_string(out->description,sizeof(out->description),cJSON_GetObjectItem(info,"description"),false)<0||
	   copy_string(out->url,sizeof(out->url),cJSON_GetObjectItem(info,"url"),false)<0||
	   copy_string(out->icon,sizeof(out->icon),cJSON_GetObjectItem(info,"icon"),true)<0||
	   !pkgd_identifier_valid(out->id))goto fail;
	if(!cJSON_IsArray(configs)){errno=EINVAL;goto fail;}
	config_count=(size_t)cJSON_GetArraySize(configs);
	if(!config_count||config_count>PKGD_CONFIG_MAX){errno=EINVAL;goto fail;}
	out->config_count=config_count;
	for(size_t i=0;i<config_count;i++){
		if(parse_config(out->configs+i,cJSON_GetArrayItem(configs,(int)i),out->id)<0)goto fail;
		for(size_t j=0;j<i;j++)if(out->configs[i].type==out->configs[j].type){errno=EEXIST;goto fail;}
	}
	if(pkgd_manifest_validate_paths(out)<0)goto fail;
	cJSON_Delete(root);return 0;
fail:
	cJSON_Delete(root);memset(out,0,sizeof(*out));return -1;
}

int pkgd_manifest_legacy_icon(pkgd_manifest*out,const char*xml,size_t length,const char*archive){
	mxml_node_t*tree,*root,*node;
	const char*value;
	if(!out||!xml||!length||!archive){errno=EINVAL;return -1;}
	memset(out,0,sizeof(*out));
	if(!(tree=mxmlLoadString(NULL,xml,MXML_OPAQUE_CALLBACK))){errno=EINVAL;return -1;}
	root=mxmlFindElement(tree,tree,"SimpleInitIconTheme",NULL,NULL,MXML_DESCEND_FIRST);
	if(!root){mxmlDelete(tree);errno=EINVAL;return -1;}
	value=mxmlElementGetAttr(root,"compatible");
	if(value){char*end;long compatible=strtol(value,&end,10);if(*end||end==value||compatible<1||compatible>2){mxmlDelete(tree);errno=EINVAL;return -1;}}
	node=mxmlFindElement(root,root,"Id",NULL,NULL,MXML_DESCEND_FIRST);
	value=node?mxmlGetOpaque(node):NULL;
	if(!value||!value[0])value="legacy-icon-theme";
	if(strlen(value)>=sizeof(out->id)){mxmlDelete(tree);errno=E2BIG;return -1;}
	const char*base=strrchr(archive,'/');base=base?base+1:archive;
	if(!base[0]||!strcmp(value,"legacy-icon-theme"))snprintf(out->id,sizeof(out->id),"legacy-%s",base[0]?base:"icon-theme");
	else if(strncmp(value,"legacy-",7))snprintf(out->id,sizeof(out->id),"legacy-%s",value);
	else snprintf(out->id,sizeof(out->id),"%s",value);
	if(!pkgd_identifier_valid(out->id)){mxmlDelete(tree);errno=EINVAL;return -1;}
	node=mxmlFindElement(root,root,"Name",NULL,NULL,MXML_DESCEND_FIRST);
	value=node?mxmlGetOpaque(node):NULL;
	if(!value||!value[0])value=out->id;
	if(strlen(value)>=sizeof(out->name)){mxmlDelete(tree);errno=E2BIG;return -1;}
	strcpy(out->name,value);
	out->version=PKGD_MANIFEST_VERSION;out->code=1;out->version_text[0]='1';out->version_text[1]=0;
	strcpy(out->icon,"/icon-theme.xml");
	out->config_count=1;out->configs[0].type=PKGD_CONFIG_ICON_THEME;strcpy(out->configs[0].entry,"/icon-theme.xml");
	mxmlDelete(tree);return 0;
}
