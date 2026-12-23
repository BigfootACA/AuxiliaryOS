/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"pkgd.h"
#include<pkgd/manifest.h>
#include<cJSON.h>
#include<defines.h>
#include<mxml.h>
#include<errno.h>
#include<limits.h>
#include<math.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>

static bool permission_bus_valid(const char*path);

static bool utf8_valid(const char*text,size_t length){
	for(size_t at=0;at<length;){
		unsigned char c=(unsigned char)text[at++];uint32_t code;size_t need;
		if(!c)return false;
		if(c<0x80)continue;
		if(c>=0xc2&&c<=0xdf)code=c&0x1fU,need=1;
		else if(c>=0xe0&&c<=0xef)code=c&0x0fU,need=2;
		else if(c>=0xf0&&c<=0xf4)code=c&0x07U,need=3;
		else return false;
		if(at+need>length)return false;
		for(size_t i=0;i<need;i++){
			unsigned char next=(unsigned char)text[at++];
			if((next&0xc0U)!=0x80U)return false;
			code=(code<<6)|(next&0x3fU);
		}
		if((need==2&&code<0x800U)||(need==3&&code<0x10000U)||
		   (code>=0xd800U&&code<=0xdfffU)||code>0x10ffffU)return false;
	}
	return true;
}

static bool escaped_nul(const char*json,size_t length){
	/* A backslash escapes what follows, so the second of a pair starts nothing. */
	for(size_t at=0;at+1U<length;at++){
		if(json[at]!='\\')continue;
		if(at+5U<length&&!memcmp(json+at+1U,"u0000",5))return true;
		at++;
	}
	return false;
}

static bool key_allowed(const char*name,const char*const*keys,size_t count){
	for(size_t i=0;i<count;i++)if(!strcmp(name,keys[i]))return true;
	return false;
}

static int object_keys(const cJSON*object,const char*const*keys,size_t count){
	const cJSON*item;
	if(!cJSON_IsObject(object)){errno=EINVAL;return -1;}
	for(item=object->child;item;item=item->next){
		if(!item->string||!key_allowed(item->string,keys,count)){errno=EINVAL;return -1;}
		for(const cJSON*other=object->child;other!=item;other=other->next)
			if(!strcmp(other->string,item->string)){errno=EEXIST;return -1;}
	}
	return 0;
}

static int copy_string(char*out,size_t size,const cJSON*value,bool required){
	const char*text;size_t length;
	if((!value||cJSON_IsNull(value))&&!required){out[0]=0;return 0;}
	if(!value||!cJSON_IsString(value)||!(text=cJSON_GetStringValue(value))){errno=EINVAL;return -1;}
	length=strlen(text);
	if((!length&&required)||length>=size||!utf8_valid(text,length)){errno=EINVAL;return -1;}
	memcpy(out,text,length+1U);return 0;
}

static int optional_string(char*out,size_t size,const cJSON*object,const char*key,bool required){
	return copy_string(out,size,cJSON_GetObjectItem(object,key),required);
}

static bool integer_value(const cJSON*value,int64_t minimum,int64_t maximum,int64_t*out){
	double number;
	if(!cJSON_IsNumber(value))return false;
	number=cJSON_GetNumberValue(value);
	if(!isfinite(number)||number<(double)minimum||number>(double)maximum||
	   number!=(double)(int64_t)number)return false;
	*out=(int64_t)number;return true;
}

static bool boolean_value(const cJSON*value,bool*out){
	if(!cJSON_IsBool(value))return false;
	*out=cJSON_IsTrue(value);return true;
}

static bool positive_number(const cJSON*value){
	double number;
	if(!cJSON_IsNumber(value))return false;
	number=cJSON_GetNumberValue(value);
	/* Written out with fewer digits than it was read with, it must not reach a million. */
	return number>0&&number<=999999;
}

static bool locale_valid(const char*text){
	size_t length=strlen(text);
	if(!length||length>=GUI_DESKTOP_ENTRY_LOCALE_MAX)return false;
	for(size_t i=0;i<length;i++){
		unsigned char c=(unsigned char)text[i];
		if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||
		   c=='_'||c=='-'||c=='@'||c=='.')continue;
		return false;
	}
	return true;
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
	if(!strcmp(text,".")||!strcmp(text,".."))return false;
	for(size_t i=0;i<length;i++){
		unsigned char c=(unsigned char)text[i];
		if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='_'||c=='-')continue;
		return false;
	}
	return true;
}

static int parse_string_array(const cJSON*array,char*out,size_t item_size,size_t maximum,size_t*count){
	const cJSON*item;size_t used=0;
	if(!cJSON_IsArray(array)){errno=EINVAL;return -1;}
	for(item=array->child;item;item=item->next){
		const char*text;
		if(used>=maximum||!cJSON_IsString(item)||!(text=cJSON_GetStringValue(item))||
		   !text[0]||strlen(text)>=item_size||!utf8_valid(text,strlen(text))){errno=EINVAL;return -1;}
		for(size_t i=0;i<used;i++)if(!strcmp(out+i*item_size,text)){errno=EEXIST;return -1;}
		strcpy(out+used*item_size,text);used++;
	}
	*count=used;return 0;
}

static int parse_localized(const cJSON*object,const char*key,
	gui_desktop_entry_name*names,size_t maximum,size_t*count
){
	const cJSON*localized=cJSON_GetObjectItem(object,key);const cJSON*item;size_t used=0;
	if(!localized)return 0;
	if(!cJSON_IsObject(localized)){errno=EINVAL;return -1;}
	for(item=localized->child;item;item=item->next){
		const char*text;
		if(used>=maximum||!item->string||!locale_valid(item->string)||
		   !cJSON_IsString(item)||!(text=cJSON_GetStringValue(item))||!text[0]||
		   strlen(text)>=sizeof(names[used].name)||!utf8_valid(text,strlen(text))){errno=EINVAL;return -1;}
		for(size_t i=0;i<used;i++)if(!strcmp(names[i].locale,item->string)){errno=EEXIST;return -1;}
		strcpy(names[used].locale,item->string);strcpy(names[used].name,text);used++;
	}
	*count=used;return 0;
}

static bool prefixed_id(const char*id,const char*package){
	size_t length=strlen(package);
	return pkgd_identifier_valid(id)&&strlen(id)>length+1U&&
		!strncmp(id,package,length)&&id[length]=='.';
}

static bool component_valid(const char*component){
	const char*slash=strchr(component,'/');
	char package[PKGD_COMPONENT_MAX],name[PKGD_COMPONENT_MAX];
	size_t length;
	if(!slash||slash==component||!slash[1]||strchr(slash+1,'/'))return false;
	length=(size_t)(slash-component);
	if(length>=sizeof(package)||strlen(slash+1)>=sizeof(name))return false;
	memcpy(package,component,length);package[length]=0;strcpy(name,slash+1);
	return pkgd_identifier_valid(package)&&pkgd_identifier_valid(name);
}

static bool contains_string(const cJSON*array,const char*value){
	const cJSON*item;
	if(!cJSON_IsArray(array))return false;
	for(item=array->child;item;item=item->next){
		const char*text=cJSON_GetStringValue(item);
		if(text&&!strcmp(text,value))return true;
	}
	return false;
}

static int check_string_list(const cJSON*array,size_t maximum,size_t item_size,
	bool(*valid)(const char*)
){
	const cJSON*item;char seen[16][PKGD_FILTER_ACTION_MAX];size_t count=0;
	if(!cJSON_IsArray(array)){errno=EINVAL;return -1;}
	for(item=array->child;item;item=item->next){
		const char*text;
		if(count>=maximum||count>=sizeof(seen)/sizeof(seen[0])||!cJSON_IsString(item)||
		   !(text=cJSON_GetStringValue(item))||!text[0]||strlen(text)>=item_size||
		   !utf8_valid(text,strlen(text))||(valid&&!valid(text))){errno=EINVAL;return -1;}
		for(size_t i=0;i<count;i++)if(!strcmp(seen[i],text)){errno=EEXIST;return -1;}
		strcpy(seen[count++],text);
	}
	return 0;
}

static const char*const display_types[PKGD_DISPLAY_TYPE_MAX]={
	"Watch","Phone","Tablet","Desktop","TV","Handheld","Car","Kiosk","E-ink",
};

static bool display_type_valid(const char*type){
	for(size_t i=0;i<ARRAY_SIZE(display_types);i++)
		if(!strcmp(type,display_types[i]))return true;
	return false;
}

static bool filter_mime_valid(const char*text){
	const char*slash=strchr(text,'/');
	if(!slash||slash==text||!slash[1]||strchr(slash+1,'/'))return false;
	for(;*text;text++)if((unsigned char)*text<' '||*text=='\"')return false;
	return true;
}

static bool filter_scheme_valid(const char*text){
	if(!((text[0]>='a'&&text[0]<='z')||(text[0]>='A'&&text[0]<='Z')))return false;
	for(text++;*text;text++){
		char c=*text;
		if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='+'||c=='-'||c=='.')continue;
		return false;
	}
	return true;
}

static int parse_filter_data(const cJSON*object){
	static const char*const keys[]={"mime","scheme","host","port","pathPrefix"};
	const cJSON*value;int64_t port;bool any=false;
	if(object_keys(object,keys,sizeof(keys)/sizeof(keys[0]))<0)return -1;
	value=cJSON_GetObjectItem(object,"mime");
	if(value){const char*text;if(!cJSON_IsString(value)||!(text=cJSON_GetStringValue(value))||
		strlen(text)>=PKGD_FILTER_MIME_MAX||!filter_mime_valid(text)){errno=EINVAL;return -1;}any=true;}
	value=cJSON_GetObjectItem(object,"scheme");
	if(value){const char*text;if(!cJSON_IsString(value)||!(text=cJSON_GetStringValue(value))||
		strlen(text)>=PKGD_FILTER_SCHEME_MAX||!filter_scheme_valid(text)){errno=EINVAL;return -1;}any=true;}
	value=cJSON_GetObjectItem(object,"host");
	if(value){const char*text;if(!cJSON_IsString(value)||!(text=cJSON_GetStringValue(value))||
		!text[0]||strlen(text)>=PKGD_FILTER_HOST_MAX||!utf8_valid(text,strlen(text))){errno=EINVAL;return -1;}any=true;}
	value=cJSON_GetObjectItem(object,"port");
	if(value){if(!integer_value(value,1,65535,&port)){errno=EINVAL;return -1;}any=true;}
	value=cJSON_GetObjectItem(object,"pathPrefix");
	if(value){const char*text;if(!cJSON_IsString(value)||!(text=cJSON_GetStringValue(value))||
		text[0]!='/'||strlen(text)>=PKGD_FILTER_PATH_MAX||!utf8_valid(text,strlen(text))){errno=EINVAL;return -1;}any=true;}
	if(!any){errno=EINVAL;return -1;}
	return 0;
}

static int parse_filter(const cJSON*object){
	static const char*const keys[]={"actions","categories","data"};
	const cJSON*actions=cJSON_GetObjectItem(object,"actions");
	const cJSON*data=cJSON_GetObjectItem(object,"data");
	const cJSON*categories;
	if(object_keys(object,keys,sizeof(keys)/sizeof(keys[0]))<0||!actions||
	   check_string_list(actions,8,PKGD_FILTER_ACTION_MAX,pkgd_identifier_valid)<0||
	   !actions->child){errno=EINVAL;return -1;}
	categories=cJSON_GetObjectItem(object,"categories");
	if(categories&&check_string_list(categories,8,PKGD_FILTER_CATEGORY_MAX,pkgd_identifier_valid)<0)return -1;
	if(data){
		const cJSON*item;size_t count=0;
		if(!cJSON_IsArray(data)){errno=EINVAL;return -1;}
		for(item=data->child;item;item=item->next)
			if(++count>8||parse_filter_data(item)<0)return -1;
	}
	return 0;
}

static int parse_filters(const cJSON*array,char*saved,size_t size){
	const cJSON*item;size_t count=0;
	if(!cJSON_IsArray(array)){errno=EINVAL;return -1;}
	for(item=array->child;item;item=item->next)
		if(++count>32||parse_filter(item)<0){errno=count>32?E2BIG:errno;return -1;}
	if(saved&&size){
		char*text=cJSON_PrintUnformatted(array);
		if(!text){errno=ENOMEM;return -1;}
		if(strlen(text)>=size){free(text);errno=E2BIG;return -1;}
		strcpy(saved,text);free(text);
	}
	return 0;
}

static int parse_dp(const cJSON*object,double*width,double*height){
	static const char*const keys[]={"width","height"};
	const cJSON*value;
	if(object_keys(object,keys,sizeof(keys)/sizeof(keys[0]))<0)return -1;
	value=cJSON_GetObjectItem(object,"width");
	if(!positive_number(value)){errno=EINVAL;return -1;}
	*width=cJSON_GetNumberValue(value);
	value=cJSON_GetObjectItem(object,"height");
	if(!positive_number(value)){errno=EINVAL;return -1;}
	*height=cJSON_GetNumberValue(value);
	return 0;
}

static int parse_compatibility(pkgd_activity*activity,const cJSON*object){
	static const char*const keys[]={"policy","sizeDp"};
	const cJSON*policy=cJSON_GetObjectItem(object,"policy");
	const char*name;double width=0,height=0;
	if(object_keys(object,keys,sizeof(keys)/sizeof(keys[0]))<0||!cJSON_IsString(policy)||
	   !(name=cJSON_GetStringValue(policy))){errno=EINVAL;return -1;}
	if(!strcmp(name,"none")){
		if(cJSON_GetObjectItem(object,"sizeDp")){errno=EINVAL;return -1;}
	}else if(!strcmp(name,"letterbox")||!strcmp(name,"scale")){
		if(parse_dp(cJSON_GetObjectItem(object,"sizeDp"),&width,&height)<0)return -1;
	}else{errno=EINVAL;return -1;}
	strcpy(activity->compatibility_policy,name);activity->has_compatibility=true;
	activity->compatibility_width=width;activity->compatibility_height=height;
	return 0;
}

static int parse_window(pkgd_activity*activity,const cJSON*object){
	static const char*const keys[]={"minimumDp","preferredDp","resizable","supportedTypes","compatibility",
		"noKeyboardFocus","fullscreen"};
	const cJSON*minimum=cJSON_GetObjectItem(object,"minimumDp");
	const cJSON*preferred=cJSON_GetObjectItem(object,"preferredDp");
	const cJSON*resizable=cJSON_GetObjectItem(object,"resizable");
	const cJSON*types=cJSON_GetObjectItem(object,"supportedTypes");
	const cJSON*compatibility=cJSON_GetObjectItem(object,"compatibility");
	const cJSON*no_focus=cJSON_GetObjectItem(object,"noKeyboardFocus");
	const cJSON*fullscreen=cJSON_GetObjectItem(object,"fullscreen");
	if(object_keys(object,keys,sizeof(keys)/sizeof(keys[0]))<0)return -1;
	if((no_focus&&!boolean_value(no_focus,&activity->no_keyboard_focus))||
	   (fullscreen&&!boolean_value(fullscreen,&activity->fullscreen))){errno=EINVAL;return -1;}
	if(minimum&&parse_dp(minimum,&activity->minimum_width,&activity->minimum_height)<0)return -1;
	if(preferred&&parse_dp(preferred,&activity->preferred_width,&activity->preferred_height)<0)return -1;
	if(minimum&&preferred&&(activity->minimum_width>activity->preferred_width||
	   activity->minimum_height>activity->preferred_height)){errno=EINVAL;return -1;}
	if(resizable&&!boolean_value(resizable,&activity->resizable)){errno=EINVAL;return -1;}
	if(types){
		const cJSON*item;
		if(!cJSON_IsArray(types)||!types->child){errno=EINVAL;return -1;}
		for(item=types->child;item;item=item->next){
			const char*text;
			if(activity->supported_type_count>=PKGD_DISPLAY_TYPE_MAX||!cJSON_IsString(item)||
			   !(text=cJSON_GetStringValue(item))||!display_type_valid(text)||
			   strlen(text)>=sizeof(activity->supported_types[0])){errno=EINVAL;return -1;}
			for(size_t i=0;i<activity->supported_type_count;i++)
				if(!strcmp(activity->supported_types[i],text)){errno=EEXIST;return -1;}
			strcpy(activity->supported_types[activity->supported_type_count++],text);
		}
	}
	if(compatibility&&parse_compatibility(activity,compatibility)<0)return -1;
	if(!activity->resizable||(activity->supported_type_count&&
	   activity->supported_type_count<ARRAY_SIZE(display_types))){
		if(!activity->has_compatibility||!strcmp(activity->compatibility_policy,"none")){
			errno=EINVAL;return -1;
		}
	}
	return 0;
}

static int parse_activity_entry(pkgd_activity*activity,const cJSON*object){
	static const char*const keys[]={"view","css","script"};
	if(object_keys(object,keys,sizeof(keys)/sizeof(keys[0]))<0||
	   optional_string(activity->view,sizeof(activity->view),object,"view",true)<0||
	   optional_string(activity->css,sizeof(activity->css),object,"css",false)<0||
	   optional_string(activity->script,sizeof(activity->script),object,"script",false)<0||
	   !pkgd_path_valid(activity->view)||
	   (activity->css[0]&&!pkgd_path_valid(activity->css))||
	   (activity->script[0]&&!pkgd_path_valid(activity->script))){errno=EINVAL;return -1;}
	return 0;
}

static bool launch_option_valid(const char*text){
	size_t length=strlen(text);
	if(length==2U)return text[0]=='-'&&strspn(text+1,"abcdefghijklmnopqrstuvwxyz0123456789")==1U;
	return length>2U&&length<sizeof(((pkgd_launch_argument*)0)->name)&&
		text[0]=='-'&&text[1]=='-'&&text[2]!='-'&&
		strspn(text,"abcdefghijklmnopqrstuvwxyz0123456789-")==length;
}

static int parse_launch_arguments(pkgd_activity*activity,const cJSON*object){
	if(!cJSON_IsObject(object)){errno=EINVAL;return -1;}
	for(const cJSON*item=object->child;item;item=item->next){
		pkgd_launch_argument*argument=activity->launch_arguments+activity->launch_argument_count;
		const char*type=cJSON_IsString(item)?cJSON_GetStringValue(item):NULL;
		if(activity->launch_argument_count>=PKGD_LAUNCH_ARGUMENT_MAX||!type||
		   (strcmp(type,"none")&&strcmp(type,"text")&&strcmp(type,"path")&&strcmp(type,"display"))||
		   !item->string||!launch_option_valid(item->string)){errno=EINVAL;return -1;}
		for(size_t i=0;i<activity->launch_argument_count;i++)
			if(!strcmp(activity->launch_arguments[i].name,item->string)){errno=EEXIST;return -1;}
		strcpy(argument->name,item->string);strcpy(argument->type,type);
		activity->launch_argument_count++;
	}
	return 0;
}

static int parse_activity(pkgd_activity*activity,const cJSON*object,const char*package){
	static const char*const keys[]={"id","exported","permission","entry","launchMode",
		"launchArguments","stateSchema","window","filters","desktopEntry"};
	const cJSON*value,*entry,*filters;int64_t number;
	memset(activity,0,sizeof(*activity));
	if(object_keys(object,keys,sizeof(keys)/sizeof(keys[0]))<0||
	   optional_string(activity->id,sizeof(activity->id),object,"id",true)<0||
	   !prefixed_id(activity->id,package)||
	   !(value=cJSON_GetObjectItem(object,"exported"))||
	   !boolean_value(value,&activity->exported)||
	   optional_string(activity->permission,sizeof(activity->permission),object,"permission",false)<0||
	   (activity->permission[0]&&!pkgd_identifier_valid(activity->permission))){errno=EINVAL;return -1;}
	entry=cJSON_GetObjectItem(object,"entry");
	if(!entry||parse_activity_entry(activity,entry)<0)return -1;
	value=cJSON_GetObjectItem(object,"launchMode");
	if(value){
		const char*text;
		if(!cJSON_IsString(value)||!(text=cJSON_GetStringValue(value))||
		   strlen(text)>=sizeof(activity->launch_mode)||
		   (strcmp(text,"standard")&&strcmp(text,"singleTop")&&strcmp(text,"singleTask"))){errno=EINVAL;return -1;}
		strcpy(activity->launch_mode,text);
	}else strcpy(activity->launch_mode,"standard");
	value=cJSON_GetObjectItem(object,"launchArguments");
	if(value&&parse_launch_arguments(activity,value)<0)return -1;
	value=cJSON_GetObjectItem(object,"stateSchema");
	if(value){if(!integer_value(value,1,INT32_MAX,&number)){errno=EINVAL;return -1;}activity->state_schema=(int)number;}
	else activity->state_schema=1;
	value=cJSON_GetObjectItem(object,"window");
	if(value&&parse_window(activity,value)<0)return -1;
	filters=cJSON_GetObjectItem(object,"filters");
	if(filters&&parse_filters(filters,activity->filters_json,sizeof(activity->filters_json))<0)return -1;
	if(filters)for(const cJSON*item=filters->child;item;item=item->next){
		const cJSON*actions=cJSON_GetObjectItem(item,"actions");
		const cJSON*categories=cJSON_GetObjectItem(item,"categories");
		if(contains_string(actions,"org.auxiliaryos.intent.action.MAIN")&&
		   contains_string(categories,"org.auxiliaryos.intent.category.LAUNCHER"))activity->launcher=true;
	}
	if(optional_string(activity->desktop_entry,sizeof(activity->desktop_entry),object,"desktopEntry",false)<0||
	   (activity->desktop_entry[0]&&!pkgd_path_valid(activity->desktop_entry))){errno=EINVAL;return -1;}
	return 0;
}

static int parse_version(pkgd_manifest*out,const cJSON*object){
	static const char*const keys[]={"name","code"};
	int64_t code;
	if(object_keys(object,keys,sizeof(keys)/sizeof(keys[0]))<0||
	   optional_string(out->version_text,sizeof(out->version_text),object,"name",false)<0||
	   !integer_value(cJSON_GetObjectItem(object,"code"),1,INT32_MAX,&code)){errno=EINVAL;return -1;}
	out->code=(int)code;return 0;
}

static int parse_label(pkgd_manifest*out,const cJSON*object){
	static const char*const keys[]={"default","localized"};
	if(object_keys(object,keys,sizeof(keys)/sizeof(keys[0]))<0||
	   optional_string(out->name,sizeof(out->name),object,"default",true)<0||
	   parse_localized(object,"localized",out->localized_labels,
		sizeof(out->localized_labels)/sizeof(out->localized_labels[0]),&out->localized_label_count)<0)
		{errno=EINVAL;return -1;}
	return 0;
}

static bool native_lib_path_valid(const char *path)
{
	size_t len;
	const char *base;

	if (!pkgd_path_valid(path))
		return false;
	if (strncmp(path, "/lib/", 5))
		return false;
	len = strlen(path);
	if (len < 9U || strcmp(path + len - 3U, ".so"))
		return false;
	base = strrchr(path, '/');
	if (!base || !base[1] || !strcmp(base + 1, ".so"))
		return false;
	return true;
}

static int parse_runtime(pkgd_manifest*out,const cJSON*object){
	static const char *const keys[] = {"kind", "engine", "nativeLibs"};
	const cJSON *libs;

	if(object_keys(object,keys,sizeof(keys)/sizeof(keys[0]))<0||
	   optional_string(out->runtime_kind,sizeof(out->runtime_kind),object,"kind",true)<0||
	   optional_string(out->runtime_engine,sizeof(out->runtime_engine),object,"engine",false)<0)
		{errno=EINVAL;return -1;}
	libs = cJSON_GetObjectItem(object, "nativeLibs");
	if(!strcmp(out->runtime_kind,"native")){
		if (out->runtime_engine[0] || libs) {
			errno = EINVAL;
			return -1;
		}
	}else if(!strcmp(out->runtime_kind,"script")){
		if(!out->runtime_engine[0]){errno=EINVAL;return -1;}
		if (libs) {
			const cJSON *item;

			if (!cJSON_IsArray(libs)) {
				errno = EINVAL;
				return -1;
			}
			for (item = libs->child; item; item = item->next) {
				const char *base_a, *base_b;

				if (!cJSON_IsString(item) ||
				    !item->valuestring ||
				    !native_lib_path_valid(item->valuestring) ||
				    strlen(item->valuestring) >= PKGD_PATH_MAX) {
					errno = EINVAL;
					return -1;
				}
				if (out->native_lib_count >= PKGD_NATIVE_LIB_MAX) {
					errno = E2BIG;
					return -1;
				}
				base_a = strrchr(item->valuestring, '/');
				for (size_t i = 0; i < out->native_lib_count; i++) {
					base_b = strrchr(out->native_libs[i], '/');
					if (!strcmp(base_a + 1, base_b + 1)) {
						errno = EEXIST;
						return -1;
					}
				}
				strcpy(out->native_libs[out->native_lib_count++],
				       item->valuestring);
			}
		}
	}else{errno=EINVAL;return -1;}
	return 0;
}

static int parse_instances(pkgd_manifest*out,const cJSON*object){
	static const char*const keys[]={"supportsMultiple"};
	const cJSON*value=cJSON_GetObjectItem(object,"supportsMultiple");
	if(object_keys(object,keys,sizeof(keys)/sizeof(keys[0]))<0||
	   (value&&!boolean_value(value,&out->supports_multiple))){errno=EINVAL;return -1;}
	return 0;
}

static int parse_shell_policy(pkgd_manifest*out,const cJSON*object){
	static const char*const keys[]={"car","kiosk"};
	static const char*const car_keys[]={"supported","activities"};
	static const char*const kiosk_keys[]={"entry","recoveryComponent"};
	const cJSON*car=cJSON_GetObjectItem(object,"car");
	const cJSON*kiosk=cJSON_GetObjectItem(object,"kiosk");
	if(object_keys(object,keys,sizeof(keys)/sizeof(keys[0]))<0)return -1;
	if(car){
		const cJSON*supported=cJSON_GetObjectItem(car,"supported");
		const cJSON*activities=cJSON_GetObjectItem(car,"activities");
		if(object_keys(car,car_keys,sizeof(car_keys)/sizeof(car_keys[0]))<0||
		   !supported||!boolean_value(supported,&out->car_supported)){errno=EINVAL;return -1;}
		if(activities){
			if(parse_string_array(activities,out->car_activities[0],
				sizeof(out->car_activities[0]),PKGD_ACTIVITY_MAX,&out->car_activity_count)<0)return -1;
		}else out->car_activity_count=0;
		if(out->car_supported?!out->car_activity_count:out->car_activity_count){errno=EINVAL;return -1;}
	}else out->car_supported=false;
	if(kiosk){
		if(object_keys(kiosk,kiosk_keys,sizeof(kiosk_keys)/sizeof(kiosk_keys[0]))<0||
		   optional_string(out->kiosk_entry,sizeof(out->kiosk_entry),kiosk,"entry",true)<0||
		   optional_string(out->kiosk_recovery,sizeof(out->kiosk_recovery),kiosk,
			"recoveryComponent",true)<0||!pkgd_identifier_valid(out->kiosk_entry)||
		   !component_valid(out->kiosk_recovery)){errno=EINVAL;return -1;}
	}else out->kiosk_entry[0]=out->kiosk_recovery[0]=0;
	return 0;
}

static bool name_list_unique(const char(*names)[PKGD_PERMISSION_NAME_MAX],size_t count){
	for(size_t i=0;i<count;i++)
		for(size_t j=i+1;j<count;j++)
			if(!strcmp(names[i],names[j]))return false;
	return true;
}

static int parse_permissions(pkgd_manifest*out,const cJSON*object){
	static const char*const keys[]={"uses","declares","bus","groups"};
	const cJSON*uses=cJSON_GetObjectItem(object,"uses");
	const cJSON*declares=cJSON_GetObjectItem(object,"declares");
	const cJSON*bus=cJSON_GetObjectItem(object,"bus");
	const cJSON*groups=cJSON_GetObjectItem(object,"groups");
	if(object_keys(object,keys,sizeof(keys)/sizeof(keys[0]))<0)return -1;
	if(uses&&parse_string_array(uses,out->permission_uses[0],
		sizeof(out->permission_uses[0]),PKGD_PERMISSION_MAX,&out->permission_use_count)<0)return -1;
	if(declares&&parse_string_array(declares,out->permission_declares[0],
		sizeof(out->permission_declares[0]),PKGD_PERMISSION_MAX,&out->permission_declare_count)<0)return -1;
	if(bus&&parse_string_array(bus,out->permission_bus[0],
		sizeof(out->permission_bus[0]),PKGD_PERMISSION_MAX,&out->permission_bus_count)<0)return -1;
	if(groups&&parse_string_array(groups,out->permission_groups[0],
		sizeof(out->permission_groups[0]),PKGD_PERMISSION_GROUP_MAX,
		&out->permission_group_count)<0)return -1;
	for(size_t i=0;i<out->permission_use_count;i++)
		if(!pkgd_identifier_valid(out->permission_uses[i])){errno=EINVAL;return -1;}
	for(size_t i=0;i<out->permission_declare_count;i++)
		if(!pkgd_identifier_valid(out->permission_declares[i])){errno=EINVAL;return -1;}
	for(size_t i=0;i<out->permission_bus_count;i++)
		if(!permission_bus_valid(out->permission_bus[i])){errno=EINVAL;return -1;}
	for(size_t i=0;i<out->permission_group_count;i++)
		if(!pkgd_identifier_valid(out->permission_groups[i])){errno=EINVAL;return -1;}
	if(!name_list_unique(out->permission_uses,out->permission_use_count)||
	   !name_list_unique(out->permission_declares,out->permission_declare_count)||
	   !name_list_unique(out->permission_bus,out->permission_bus_count)||
	   !name_list_unique(out->permission_groups,out->permission_group_count)){
		errno=EEXIST;return -1;
	}
	return 0;
}

typedef struct pkgd_permission_entry{
	char name[PKGD_PERMISSION_NAME_MAX],level[16],signer[65],gid[PKGD_ACTIVITY_ID_MAX];
	char bus[PKGD_PERMISSION_NAME_MAX];
}pkgd_permission_entry;

typedef struct pkgd_permission_group_entry{
	char name[PKGD_PERMISSION_NAME_MAX],level[16];
	char permissions[PKGD_PERMISSION_MAX][PKGD_PERMISSION_NAME_MAX];
	size_t permission_count;
}pkgd_permission_group_entry;

static bool permission_level_valid(const char*level){
	static const char*const levels[]={"normal","dangerous","signature","system"};
	for(size_t i=0;i<ARRAY_SIZE(levels);i++)if(!strcmp(level,levels[i]))return true;
	return false;
}

static unsigned permission_level_rank(const char*level){
	if(!strcmp(level,"normal"))return 0;
	if(!strcmp(level,"dangerous"))return 1;
	if(!strcmp(level,"signature"))return 2;
	if(!strcmp(level,"system"))return 3;
	return UINT_MAX;
}

static bool permission_level_stricter(const char*left,const char*right){
	return permission_level_rank(left)>permission_level_rank(right);
}

static bool permission_bus_valid(const char*path){
	const char*colon,*slash;size_t path_length;
	if(!path||!path[0]||strlen(path)>=PKGD_PERMISSION_NAME_MAX||path[0]!='/')return false;
	if(!strncmp(path,"/kernel",7)&&(path[7]==0||path[7]=='/'))return false;
	if(strstr(path,"..")||strstr(path,"//")||strpbrk(path,"*?[]\\ \t\r\n"))return false;
	for(const unsigned char*p=(const void*)path;*p;p++)
		if(*p<'!'||*p>126)return false;
	colon=strrchr(path,':');path_length=colon?(size_t)(colon-path):strlen(path);
	if(colon){
		if(strchr(path,':')!=colon||!colon[1])return false;
		for(const char*access=colon+1;*access;access++)
			if(*access!='r'&&*access!='w'&&*access!='x')return false;
	}
	if(path_length<3||path[path_length-1]=='/')return false;
	slash=NULL;
	for(size_t i=0;i<path_length;i++)if(path[i]=='/')slash=path+i;
	return slash&&slash!=path&&slash+1<path+path_length;
}

static int policy_line(FILE*file,char**line,size_t*capacity){
	const size_t limit=PKGD_PERMISSION_NAME_MAX+sizeof(" system")+
		PKGD_PERMISSION_MAX*(PKGD_PERMISSION_NAME_MAX+1U);
	size_t length=0;int character;
	if(!*line){
		if(!(*line=malloc(limit+1U)))return -1;
		*capacity=limit+1U;
	}
	while((character=fgetc(file))!=EOF){
		if(character=='\n'){(*line)[length]=0;return 1;}
		if(!character||length>=limit){errno=EINVAL;return -1;}
		(*line)[length++]=(char)character;
	}
	if(ferror(file)){if(!errno)errno=EIO;return -1;}
	if(length){errno=EINVAL;return -1;}
	return 0;
}

static int permission_table_load(const char*path,pkgd_permission_entry*out,size_t*count){
	FILE*file=fopen(path,"r");char*line=NULL;size_t capacity=0,used=0;int read_result;
	if(!file)return -1;
	while((read_result=policy_line(file,&line,&capacity))>0){
		if(line[0]=='#' || line[0]=='\r')continue;
		char*save=NULL,*name=strtok_r(line," \t\r\n",&save),*level=name?strtok_r(NULL," \t\r\n",&save):NULL,*attribute;
		bool signer=false,gid=false,bus=false;
		if(!name||!level||used>=PKGD_PERMISSION_MAX||strlen(name)>=PKGD_PERMISSION_NAME_MAX||
		   strlen(level)>=sizeof(out[0].level)||!pkgd_identifier_valid(name)||
		   !permission_level_valid(level)){errno=EINVAL;goto fail;}
		for(size_t i=0;i<used;i++)
			if(!strcmp(out[i].name,name)){errno=EEXIST;goto fail;}
		memset(out+used,0,sizeof(*out));strcpy(out[used].name,name);strcpy(out[used].level,level);
		while((attribute=strtok_r(NULL," \t\r\n",&save))){
			const char*value=strchr(attribute,'=');
			size_t key=value?(size_t)(value-attribute):0;
			if(!value||value==attribute||!value[1]||strchr(value+1,'=')){errno=EINVAL;goto fail;}
			if(key==6&&!strncmp(attribute,"signer=",6)){
				if(signer||strlen(value+1)>=sizeof(out[0].signer)||
				   !pkgd_identifier_valid(value+1)){errno=EINVAL;goto fail;}
				strcpy(out[used].signer,value+1);signer=true;
			}else if(key==3&&!strncmp(attribute,"gid=",4)){
				if(gid||strlen(value+1)>=sizeof(out[0].gid)||
				   !pkgd_identifier_valid(value+1)){errno=EINVAL;goto fail;}
				strcpy(out[used].gid,value+1);
				gid=true;
			}else if(key==3&&!strncmp(attribute,"bus=",4)){
				if(bus||strlen(value+1)>=sizeof(out[0].bus)||
				   !permission_bus_valid(value+1)){errno=EINVAL;goto fail;}
				strcpy(out[used].bus,value+1);
				bus=true;
			}else{errno=EINVAL;goto fail;}
		}
		if(!strcmp(level,"signature")&&(!signer||gid||bus)){errno=EINVAL;goto fail;}
		if(strcmp(level,"signature")&&signer){errno=EINVAL;goto fail;}
		used++;
	}
	if(read_result<0||ferror(file))goto fail;
	if(fclose(file)<0){file=NULL;goto fail;}
	free(line);*count=used;return 0;
fail: if(file)fclose(file);free(line);*count=0;return -1;
}

static int permission_group_load(const char*path,pkgd_permission_group_entry*out,size_t*count){
	FILE*file=fopen(path,"r");char*line=NULL;size_t capacity=0,used=0;int read_result;
	if(!file)return -1;
	while((read_result=policy_line(file,&line,&capacity))>0){
		if(line[0]=='#' || line[0]=='\r')continue;
		char*save=NULL,*name=strtok_r(line," \t\r\n",&save),*level=name?strtok_r(NULL," \t\r\n",&save):NULL,*member;
		if(!name||!level||used>=PKGD_PERMISSION_GROUP_MAX||strlen(name)>=PKGD_PERMISSION_NAME_MAX||
		   strlen(level)>=sizeof(out[0].level)||!pkgd_identifier_valid(name)||
		   !permission_level_valid(level)){errno=EINVAL;goto fail;}
		for(size_t i=0;i<used;i++)
			if(!strcmp(out[i].name,name)){errno=EEXIST;goto fail;}
		memset(out+used,0,sizeof(*out));strcpy(out[used].name,name);strcpy(out[used].level,level);
		while((member=strtok_r(NULL," \t\r\n",&save))){
			if(out[used].permission_count>=PKGD_PERMISSION_MAX||
			   strlen(member)>=PKGD_PERMISSION_NAME_MAX||!pkgd_identifier_valid(member)){
				errno=EINVAL;goto fail;
			}
			for(size_t i=0;i<out[used].permission_count;i++)
				if(!strcmp(out[used].permissions[i],member)){errno=EEXIST;goto fail;}
			strcpy(out[used].permissions[out[used].permission_count++],member);
		}
		if(!out[used].permission_count){errno=EINVAL;goto fail;}
		used++;
	}
	if(read_result<0||ferror(file))goto fail;
	if(fclose(file)<0){file=NULL;goto fail;}
	free(line);*count=used;return 0;
fail: if(file)fclose(file);free(line);*count=0;return -1;
}
static const pkgd_permission_entry*permission_find(const pkgd_permission_entry*entries,size_t count,const char*name){
	for(size_t i=0;i<count;i++)if(!strcmp(entries[i].name,name))return entries+i;
	return NULL;
}

static int permission_privapp_read(const char*path,const char*permission,const char*package_id,bool*allowed){
	FILE*file=fopen(path,"r");char*line=NULL;size_t capacity=0;int read_result,error=0;
	bool found=false;
	if(!file)return -1;
	while((read_result=policy_line(file,&line,&capacity))>0){
		char*save=NULL,*name,*package,*extra;
		if(line[0]=='#'||line[0]=='\r')continue;
		name=strtok_r(line," \t\r\n",&save);
		package=name?strtok_r(NULL," \t\r\n",&save):NULL;
		extra=package?strtok_r(NULL," \t\r\n",&save):NULL;
		if(!name||!package||extra||!pkgd_identifier_valid(name)||
		   !pkgd_identifier_valid(package)){error=EINVAL;break;}
		if(permission&&package_id&&!strcmp(name,permission)&&!strcmp(package,package_id))found=true;
	}
	if(!error&&read_result<0)error=errno?errno:EIO;
	if(fclose(file)<0&&!error)error=errno?errno:EIO;
	free(line);
	if(error){errno=error;return -1;}
	if(allowed)*allowed=found;
	return 0;
}

static int permission_policy_load(const char*table,const char*groups,const char*privapp,pkgd_permission_entry*entries,
	size_t*entry_count,pkgd_permission_group_entry*group_entries,size_t*group_count){
	*entry_count=*group_count=0;
	if(permission_table_load(table,entries,entry_count)<0)return -1;
	if(permission_group_load(groups,group_entries,group_count)<0)return -1;
	if(permission_privapp_read(privapp,NULL,NULL,NULL)<0)return -1;
	for(size_t group=0;group<*group_count;group++){
		for(size_t member=0;member<group_entries[group].permission_count;member++){
			const pkgd_permission_entry*entry=permission_find(entries,*entry_count,
				group_entries[group].permissions[member]);
			if(!entry){errno=EINVAL;return -1;}
			if(permission_level_stricter(entry->level,group_entries[group].level)){
				errno=EACCES;return -1;
			}
		}
	}
	return 0;
}

static bool permission_allowed(const pkgd_manifest*manifest,const pkgd_manifest_context*context,
	const pkgd_permission_entry*entry,const char*privapp,const char*group_level){
	const char*level=group_level&&permission_level_stricter(group_level,entry->level)?
		group_level:entry->level;
	if(!strcmp(level,"signature"))return context&&context->signer&&
		!strcmp(context->signer,entry->signer);
	if(!strcmp(level,"system")){
		bool allowed=false;
		return context&&context->system_package&&
			permission_privapp_read(privapp,entry->name,manifest->id,&allowed)==0&&allowed;
	}
	if(!strcmp(level,"dangerous"))return context&&context->dangerous_approved;
	return !strcmp(level,"normal");
}

static bool permission_install_allowed(const pkgd_manifest*manifest,
	const pkgd_manifest_context*context,const pkgd_permission_entry*entry,
	const char*privapp,const char*group_level){
	const char*level=group_level&&permission_level_stricter(group_level,entry->level)?
		group_level:entry->level;
	return !strcmp(level,"dangerous")||
		permission_allowed(manifest,context,entry,privapp,group_level);
}

static bool permission_grant_allowed(const pkgd_manifest*manifest,
	const pkgd_manifest_context*context,const pkgd_permission_entry*entry,
	const char*privapp,const char*group_level){
	const char*level=group_level&&permission_level_stricter(group_level,entry->level)?
		group_level:entry->level;
	if(!strcmp(level,"dangerous"))return context&&context->dangerous_approved;
	return permission_allowed(manifest,context,entry,privapp,group_level);
}

static int validate_permissions(const pkgd_manifest*out,const pkgd_manifest_context*context){
	const char*table=context&&context->permission_table?context->permission_table:PKGD_PERMISSION_TABLE;
	const char*groups_path=context&&context->permission_groups?context->permission_groups:PKGD_PERMISSION_GROUPS;
	const char*privapp=context&&context->privapp_permissions?context->privapp_permissions:PKGD_PRIVAPP_PERMISSIONS;
	pkgd_permission_entry*entries=calloc(PKGD_PERMISSION_MAX,sizeof(*entries));
	pkgd_permission_group_entry*groups=calloc(PKGD_PERMISSION_GROUP_MAX,sizeof(*groups));
	size_t count=0,group_count=0,result=-1;
	bool declarations=out->permission_declare_count||out->permission_use_count||
		out->permission_group_count;
	if(!entries||!groups){errno=ENOMEM;goto done;}
	if(permission_policy_load(table,groups_path,privapp,entries,&count,groups,&group_count)<0){
		if(!declarations){result=0;goto done;}
		goto done;
	}
	for(size_t i=0;i<out->permission_declare_count;i++){
		if(strncmp(out->permission_declares[i],out->id,strlen(out->id))||
		   out->permission_declares[i][strlen(out->id)]!='.'){
			errno=EINVAL;goto done;
		}
		const pkgd_permission_entry*entry=permission_find(entries,count,out->permission_declares[i]);
		if(entry){errno=EEXIST;goto done;}
	}
	for(size_t i=0;i<out->permission_group_count;i++){
		bool found=false;
		const pkgd_permission_group_entry*group=NULL;
		for(size_t j=0;j<group_count;j++)
			if(!strcmp(groups[j].name,out->permission_groups[i])){group=groups+j;found=true;}
		if(!found){errno=ENOENT;goto done;}
		for(size_t member=0;member<group->permission_count;member++)
			for(size_t declared=0;declared<out->permission_declare_count;declared++)
				if(!strcmp(group->permissions[member],out->permission_declares[declared])){
					errno=EACCES;goto done;
				}
		for(size_t member=0;member<group->permission_count;member++){
			const pkgd_permission_entry*entry=
				permission_find(entries,count,group->permissions[member]);
			if(entry&&!permission_install_allowed(out,context,entry,privapp,group->level)){
				errno=EACCES;goto done;
			}
		}
	}
	for(size_t i=0;i<out->permission_use_count;i++){
		const pkgd_permission_entry*entry=permission_find(entries,count,out->permission_uses[i]);
		if(entry&&permission_install_allowed(out,context,entry,privapp,NULL))continue;
		bool declared=false;
		for(size_t j=0;j<out->permission_declare_count;j++)
			if(!strcmp(out->permission_declares[j],out->permission_uses[i]))declared=true;
		if(!entry&&!declared){errno=ENOENT;goto done;}
		if(entry&&!permission_install_allowed(out,context,entry,privapp,NULL)){
			errno=EACCES;goto done;
		}
	}
	result=0;
done: free(groups);free(entries);return result;
}

int pkgd_permission_groups_read(const char*path,pkgd_permission_group*out,size_t*count){
	pkgd_permission_group_entry*groups=calloc(PKGD_PERMISSION_GROUP_MAX,sizeof(*groups));size_t used=0;
	if(!groups){errno=ENOMEM;return -1;}
	if(permission_group_load(path,groups,&used)<0){free(groups);return -1;}
	for(size_t i=0;i<used;i++){strcpy(out[i].name,groups[i].name);strcpy(out[i].level,groups[i].level);out[i].permission_count=groups[i].permission_count;for(size_t j=0;j<groups[i].permission_count;j++)strcpy(out[i].permissions[j],groups[i].permissions[j]);}
	free(groups);*count=used;return 0;
}

int pkgd_permission_groups_max(void){return PKGD_PERMISSION_GROUP_MAX;}

int pkgd_permission_grants(const pkgd_manifest*manifest,const pkgd_manifest_context*context,
	pkgd_permission_grant*out,size_t*count,int*policy_error){
	pkgd_permission_entry*entries=calloc(PKGD_PERMISSION_MAX,sizeof(*entries));
	pkgd_permission_group_entry*groups=calloc(PKGD_PERMISSION_GROUP_MAX,sizeof(*groups));
	const char*table=context&&context->permission_table?context->permission_table:PKGD_PERMISSION_TABLE;
	const char*gp=context&&context->permission_groups?context->permission_groups:PKGD_PERMISSION_GROUPS;
	const char*privapp=context&&context->privapp_permissions?context->privapp_permissions:PKGD_PRIVAPP_PERMISSIONS;
	size_t ec=0,gc=0,used=0,result=-1;
	*count=0;
	if(policy_error)*policy_error=0;
	if(!entries||!groups){errno=ENOMEM;goto done;}
	if(permission_policy_load(table,gp,privapp,entries,&ec,groups,&gc)<0){
		if(policy_error)*policy_error=errno?errno:EINVAL;
		result=0;goto done;
	}
	for(size_t i=0;i<manifest->permission_group_count;i++){
		for(size_t j=0;j<gc;j++){
			if(strcmp(groups[j].name,manifest->permission_groups[i]))continue;
			for(size_t k=0;k<groups[j].permission_count;k++){
				const pkgd_permission_entry*entry=permission_find(entries,ec,groups[j].permissions[k]);
				if(entry&&permission_grant_allowed(manifest,context,entry,privapp,groups[j].level)&&
				   used<PKGD_PERMISSION_MAX){
					bool duplicate=false;
					for(size_t at=0;at<used;at++)if(!strcmp(out[at].name,entry->name)){duplicate=true;break;}
					if(!duplicate){
						const char*level=permission_level_stricter(groups[j].level,entry->level)?
							groups[j].level:entry->level;
						strcpy(out[used].name,entry->name);
						strcpy(out[used++].level,level);
					}
				}
			}
			break;
		}
	}
	for(size_t i=0;i<manifest->permission_use_count;i++){
		const pkgd_permission_entry*entry=permission_find(entries,ec,manifest->permission_uses[i]);
		if(entry&&permission_grant_allowed(manifest,context,entry,privapp,NULL)&&used<PKGD_PERMISSION_MAX){
			bool duplicate=false;
			for(size_t at=0;at<used;at++)if(!strcmp(out[at].name,entry->name)){duplicate=true;break;}
			if(!duplicate){strcpy(out[used].name,entry->name);strcpy(out[used++].level,entry->level);}
		}
	}
	*count=used;result=0;
done:free(groups);free(entries);return result;
}

static int parse_service(pkgd_service_entry*service,const cJSON*object,const char*package){
	static const char*const keys[]={"id","entry","exported","permission","activation","idleMs"};
	const cJSON*value;int64_t idle;
	memset(service,0,sizeof(*service));
	if(object_keys(object,keys,sizeof(keys)/sizeof(keys[0]))<0||
	   optional_string(service->id,sizeof(service->id),object,"id",true)<0||
	   !prefixed_id(service->id,package)||
	   optional_string(service->entry,sizeof(service->entry),object,"entry",true)<0||
	   !pkgd_path_valid(service->entry)||
	   !(value=cJSON_GetObjectItem(object,"exported"))||!boolean_value(value,&service->exported)||
	   optional_string(service->permission,sizeof(service->permission),object,"permission",false)<0||
	   (service->permission[0]&&!pkgd_identifier_valid(service->permission))||
	   optional_string(service->activation,sizeof(service->activation),object,"activation",true)<0||
	   (strcmp(service->activation,"bound")&&strcmp(service->activation,"explicit"))){errno=EINVAL;return -1;}
	value=cJSON_GetObjectItem(object,"idleMs");
	if(value){if(!integer_value(value,0,86400000,&idle)){errno=EINVAL;return -1;}service->idle_ms=(int)idle;}
	return 0;
}

static int parse_receiver(pkgd_receiver*receiver,const cJSON*object,const char*package){
	static const char*const keys[]={"name","script","entry","exported","permission","priority","filters"};
	const cJSON*value,*filters;int64_t priority;
	memset(receiver,0,sizeof(*receiver));
	if(object_keys(object,keys,sizeof(keys)/sizeof(keys[0]))<0||
	   optional_string(receiver->name,sizeof(receiver->name),object,"name",true)<0||
	   !prefixed_id(receiver->name,package)||
	   optional_string(receiver->script,sizeof(receiver->script),object,"script",false)<0||
	   optional_string(receiver->entry,sizeof(receiver->entry),object,"entry",false)<0||
	   (!!receiver->script[0]==!!receiver->entry[0])||
	   (receiver->script[0]&&!pkgd_path_valid(receiver->script))||
	   (receiver->entry[0]&&!pkgd_path_valid(receiver->entry))||
	   !(value=cJSON_GetObjectItem(object,"exported"))||!boolean_value(value,&receiver->exported)||
	   optional_string(receiver->permission,sizeof(receiver->permission),object,"permission",false)<0||
	   (receiver->permission[0]&&!pkgd_identifier_valid(receiver->permission))){errno=EINVAL;return -1;}
	value=cJSON_GetObjectItem(object,"priority");
	if(value){if(!integer_value(value,-1000,1000,&priority)){errno=EINVAL;return -1;}receiver->priority=(int)priority;}
	filters=cJSON_GetObjectItem(object,"filters");
	if(!filters||!filters->child||parse_filters(filters,receiver->filters_json,
	   sizeof(receiver->filters_json))<0){errno=EINVAL;return -1;}
	return 0;
}

static int parse_tzdata(pkgd_manifest*out,const cJSON*object){
	static const char*const keys[]={"entry"};
	pkgd_config*config=&out->configs[0];
	if(out->config_count||object_keys(object,keys,sizeof(keys)/sizeof(keys[0]))<0||
	   optional_string(config->entry,sizeof(config->entry),object,"entry",true)<0||
	   !pkgd_path_valid(config->entry)){errno=EINVAL;return -1;}
	config->type=PKGD_CONFIG_TZDATA;
	out->config_count=1;
	return 0;
}

static int derive_config(pkgd_manifest*out){
	const pkgd_activity*launcher=NULL;
	if(!out->activity_count)return 0;
	if(out->config_count){errno=EINVAL;return -1;}
	for(size_t i=0;i<out->activity_count;i++)if(out->activities[i].launcher){launcher=&out->activities[i];break;}
	if(!launcher)launcher=&out->activities[0];
	pkgd_config*config=&out->configs[0];
	config->type=PKGD_CONFIG_APP;
	strcpy(config->launcher,launcher->id);
	strcpy(config->entry,launcher->view);
	config->activity_count=out->activity_count;
	for(size_t i=0;i<out->activity_count;i++)strcpy(config->activities[i],out->activities[i].view);
	out->config_count=1;return 0;
}

static int validate_shell_policy(const pkgd_manifest*out){
	for(size_t i=0;i<out->car_activity_count;i++){
		const pkgd_activity*activity=NULL;
		bool car_type=false;
		for(size_t j=0;j<out->activity_count;j++)
			if(!strcmp(out->car_activities[i],out->activities[j].id)){activity=&out->activities[j];break;}
		if(!activity||!activity->exported){errno=EINVAL;return -1;}
		for(size_t j=0;j<activity->supported_type_count;j++)
			if(!strcmp(activity->supported_types[j],"Car"))car_type=true;
		if(activity->supported_type_count&&!car_type){errno=EINVAL;return -1;}
	}
	if(out->kiosk_entry[0]){
		bool found=false,kiosk_type=false;
		const pkgd_activity*entry=NULL;
		for(size_t i=0;i<out->activity_count;i++)
			if(!strcmp(out->kiosk_entry,out->activities[i].id)&&out->activities[i].exported){
				found=true;
				entry=&out->activities[i];
			}
		if(!found){errno=EINVAL;return -1;}
		for(size_t i=0;entry&&i<entry->supported_type_count;i++)
			if(!strcmp(entry->supported_types[i],"Kiosk"))kiosk_type=true;
		if(entry&&entry->supported_type_count&&!kiosk_type){errno=EINVAL;return -1;}
	}
	return 0;
}

static int manifest_permissions_valid(const pkgd_manifest*manifest){
	if(manifest->permission_use_count>PKGD_PERMISSION_MAX||
	   manifest->permission_declare_count>PKGD_PERMISSION_MAX||
	   manifest->permission_bus_count>PKGD_PERMISSION_MAX||
	   manifest->permission_group_count>PKGD_PERMISSION_GROUP_MAX){errno=EINVAL;return -1;}
	for(size_t i=0;i<manifest->permission_use_count;i++)
		if(!pkgd_identifier_valid(manifest->permission_uses[i])){errno=EINVAL;return -1;}
	for(size_t i=0;i<manifest->permission_declare_count;i++)
		if(!pkgd_identifier_valid(manifest->permission_declares[i])){errno=EINVAL;return -1;}
	for(size_t i=0;i<manifest->permission_bus_count;i++)
		if(!permission_bus_valid(manifest->permission_bus[i])){errno=EINVAL;return -1;}
	for(size_t i=0;i<manifest->permission_group_count;i++)
		if(!pkgd_identifier_valid(manifest->permission_groups[i])){errno=EINVAL;return -1;}
	if(!name_list_unique(manifest->permission_uses,manifest->permission_use_count)||
	   !name_list_unique(manifest->permission_declares,manifest->permission_declare_count)||
	   !name_list_unique(manifest->permission_bus,manifest->permission_bus_count)||
	   !name_list_unique(manifest->permission_groups,manifest->permission_group_count)){
		errno=EEXIST;return -1;
	}
	for(size_t i=0;i<manifest->activity_count;i++)
		if(manifest->activities[i].permission[0]&&
		   !pkgd_identifier_valid(manifest->activities[i].permission)){errno=EINVAL;return -1;}
	for(size_t i=0;i<manifest->service_count;i++)
		if(manifest->services[i].permission[0]&&
		   !pkgd_identifier_valid(manifest->services[i].permission)){errno=EINVAL;return -1;}
	for(size_t i=0;i<manifest->receiver_count;i++)
		if(manifest->receivers[i].permission[0]&&
		   !pkgd_identifier_valid(manifest->receivers[i].permission)){errno=EINVAL;return -1;}
	return 0;
}

int pkgd_manifest_validate_paths(const pkgd_manifest*manifest){
	if(!manifest||!pkgd_identifier_valid(manifest->id)||
	   (manifest->icon[0]&&!pkgd_path_valid(manifest->icon))||
	   (manifest->desktop_entry[0]&&!pkgd_path_valid(manifest->desktop_entry))){errno=EINVAL;return -1;}
	if(manifest_permissions_valid(manifest)<0)return -1;
	for(size_t i=0;i<manifest->activity_count;i++){
		const pkgd_activity*activity=manifest->activities+i;
		if(!pkgd_path_valid(activity->view)||
		   (activity->css[0]&&!pkgd_path_valid(activity->css))||
		   (activity->script[0]&&!pkgd_path_valid(activity->script))||
		   (activity->desktop_entry[0]&&!pkgd_path_valid(activity->desktop_entry))){errno=EINVAL;return -1;}
	}
	for(size_t i=0;i<manifest->service_count;i++)
		if(!pkgd_path_valid(manifest->services[i].entry)){errno=EINVAL;return -1;}
	for(size_t i=0;i<manifest->receiver_count;i++)
		if((manifest->receivers[i].script[0]&&!pkgd_path_valid(manifest->receivers[i].script))||
		   (manifest->receivers[i].entry[0]&&!pkgd_path_valid(manifest->receivers[i].entry))){errno=EINVAL;return -1;}
	for (size_t i = 0; i < manifest->native_lib_count; i++) {
		if (!native_lib_path_valid(manifest->native_libs[i])) {
			errno = EINVAL;
			return -1;
		}
	}
	for(size_t i=0;i<manifest->config_count;i++){
		const pkgd_config*config=manifest->configs+i;
		if(config->entry[0]&&!pkgd_path_valid(config->entry)){errno=EINVAL;return -1;}
		for(size_t j=0;j<config->activity_count;j++)
			if(!pkgd_path_valid(config->activities[j])){errno=EINVAL;return -1;}
	}
	return 0;
}

const char*pkgd_config_type_name(pkgd_config_type type){
	switch(type){
	case PKGD_CONFIG_APP:return "app";
	case PKGD_CONFIG_ICON_THEME:return "icon-theme";
	case PKGD_CONFIG_THEME:return "theme";
	case PKGD_CONFIG_TZDATA:return "tzdata";
	default:return "none";
	}
}

const char*pkgd_manifest_title(const pkgd_manifest*manifest,const char*locale){
	const char*title;
	if(!manifest)return NULL;
	title=gui_desktop_entry_resolve_name(&manifest->desktop,locale);
	if(title)return title;
	return gui_desktop_entry_name_list(manifest->name,manifest->localized_labels,
		manifest->localized_label_count,locale);
}

static int pkgd_manifest_parse_context_impl(pkgd_manifest*out,const char*json,size_t length,
	const pkgd_manifest_context*context,bool check_policy){
	static const char*const root_keys[]={"schema","id","version","minimumFramework",
		"desktopEntry","label","icon","runtime","instances","shellPolicy","permissions",
		"tzdata","activities","services","receivers"};
	cJSON*root;const cJSON*value,*array;int64_t schema,framework;
	if(!out||!json||!length||memchr(json,0,length)){errno=EINVAL;return -1;}
	memset(out,0,sizeof(*out));
	if(escaped_nul(json,length)){errno=EINVAL;return -1;}
	root=cJSON_ParseWithLength(json,length);
	if(!root){errno=EINVAL;return -1;}
	if(object_keys(root,root_keys,sizeof(root_keys)/sizeof(root_keys[0]))<0||
	   !integer_value(cJSON_GetObjectItem(root,"schema"),PKGD_MANIFEST_VERSION,
		PKGD_MANIFEST_VERSION,&schema)||
	   optional_string(out->id,sizeof(out->id),root,"id",true)<0||!pkgd_identifier_valid(out->id)||
	   strlen(out->id)>PKGD_APP_ID_MAX||
	   optional_string(out->desktop_entry,sizeof(out->desktop_entry),root,"desktopEntry",false)<0||
	   (out->desktop_entry[0]&&!pkgd_path_valid(out->desktop_entry))||
	   optional_string(out->icon,sizeof(out->icon),root,"icon",false)<0||
	   (out->icon[0]&&!pkgd_path_valid(out->icon))){errno=EINVAL;goto fail;}
	value=cJSON_GetObjectItem(root,"version");
	if(!value||parse_version(out,value)<0)goto fail;
	value=cJSON_GetObjectItem(root,"minimumFramework");
	if(value){if(!integer_value(value,1,INT32_MAX,&framework)){errno=EINVAL;goto fail;}}
	else framework=PKGD_FRAMEWORK_VERSION;
	if(framework>PKGD_FRAMEWORK_VERSION){errno=ENOTSUP;goto fail;}
	out->minimum_framework=(int)framework;
	out->version=PKGD_MANIFEST_VERSION;
	value=cJSON_GetObjectItem(root,"label");
	if(value&&parse_label(out,value)<0)goto fail;
	value=cJSON_GetObjectItem(root,"runtime");
	if(value&&parse_runtime(out,value)<0)goto fail;
	value=cJSON_GetObjectItem(root,"instances");
	if(value&&parse_instances(out,value)<0)goto fail;
	value=cJSON_GetObjectItem(root,"shellPolicy");
	if(value&&parse_shell_policy(out,value)<0)goto fail;
	value=cJSON_GetObjectItem(root,"permissions");
	if(value&&parse_permissions(out,value)<0)goto fail;
	value=cJSON_GetObjectItem(root,"tzdata");
	if(value&&parse_tzdata(out,value)<0)goto fail;
	array=cJSON_GetObjectItem(root,"activities");
	if(array){
		const cJSON*item;
		for(item=array->child;item;item=item->next){
			if(out->activity_count>=PKGD_ACTIVITY_MAX){errno=E2BIG;goto fail;}
			if(parse_activity(&out->activities[out->activity_count++],item,out->id)<0)goto fail;
			for(size_t i=0;i+1U<out->activity_count;i++)
				if(!strcmp(out->activities[i].id,out->activities[out->activity_count-1].id)){errno=EEXIST;goto fail;}
		}
	}
	array=cJSON_GetObjectItem(root,"services");
	if(array){
		const cJSON*item;
		for(item=array->child;item;item=item->next){
			if(out->service_count>=PKGD_SERVICE_MAX){errno=E2BIG;goto fail;}
			if(parse_service(&out->services[out->service_count++],item,out->id)<0)goto fail;
			for(size_t i=0;i+1U<out->service_count;i++)
				if(!strcmp(out->services[i].id,out->services[out->service_count-1].id)){errno=EEXIST;goto fail;}
		}
	}
	array=cJSON_GetObjectItem(root,"receivers");
	if(array){
		const cJSON*item;
		for(item=array->child;item;item=item->next){
			if(out->receiver_count>=PKGD_RECEIVER_MAX){errno=E2BIG;goto fail;}
			if(parse_receiver(&out->receivers[out->receiver_count++],item,out->id)<0)goto fail;
			for(size_t i=0;i+1U<out->receiver_count;i++)
				if(!strcmp(out->receivers[i].name,out->receivers[out->receiver_count-1].name)){errno=EEXIST;goto fail;}
		}
	}
	if((check_policy&&validate_permissions(out,context)<0)||validate_shell_policy(out)<0||derive_config(out)<0||
	   pkgd_manifest_validate_paths(out)<0)goto fail;
	cJSON_Delete(root);return 0;
fail:
	cJSON_Delete(root);memset(out,0,sizeof(*out));return -1;
}

int pkgd_manifest_parse_context(pkgd_manifest*out,const char*json,size_t length,
	const pkgd_manifest_context*context){
	return pkgd_manifest_parse_context_impl(out,json,length,context,true);
}

int pkgd_manifest_parse(pkgd_manifest*out,const char*json,size_t length){
	return pkgd_manifest_parse_context_impl(out,json,length,NULL,true);
}

int pkgd_manifest_parse_stored(pkgd_manifest*out,const char*json,size_t length){
	return pkgd_manifest_parse_context_impl(out,json,length,NULL,false);
}

int pkgd_instance_policy_init(pkgd_instance_policy*policy,uint64_t memory_bytes,uint32_t revision){
	unsigned limit,system_limit;
	if(!policy){errno=EINVAL;return -1;}
	if(memory_bytes<1ULL*1024*1024*1024){
		policy->memory_class=PKGD_MEMORY_LOW;limit=1;system_limit=8;
	}else if(memory_bytes<4ULL*1024*1024*1024){
		policy->memory_class=PKGD_MEMORY_NORMAL;limit=2;system_limit=16;
	}else{
		policy->memory_class=PKGD_MEMORY_HIGH;limit=4;system_limit=32;
	}
	if(limit<PKGD_INSTANCE_LIMIT_MIN)limit=PKGD_INSTANCE_LIMIT_MIN;
	if(limit>PKGD_INSTANCE_LIMIT_MAX)limit=PKGD_INSTANCE_LIMIT_MAX;
	policy->revision=revision;policy->per_app_limit=limit;policy->system_task_limit=system_limit;
	return 0;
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
	if(!pkgd_identifier_valid(out->id)||strlen(out->id)>PKGD_APP_ID_MAX){mxmlDelete(tree);errno=EINVAL;return -1;}
	node=mxmlFindElement(root,root,"Name",NULL,NULL,MXML_DESCEND_FIRST);
	value=node?mxmlGetOpaque(node):NULL;
	if(!value||!value[0])value=out->id;
	if(strlen(value)>=sizeof(out->name)){mxmlDelete(tree);errno=E2BIG;return -1;}
	if(!utf8_valid(value,strlen(value))){mxmlDelete(tree);errno=EINVAL;return -1;}
	strcpy(out->name,value);
	out->version=PKGD_MANIFEST_VERSION;out->code=1;out->version_text[0]='1';out->version_text[1]=0;
	out->minimum_framework=PKGD_FRAMEWORK_VERSION;
	strcpy(out->icon,"/icon-theme.xml");
	out->config_count=1;out->configs[0].type=PKGD_CONFIG_ICON_THEME;strcpy(out->configs[0].entry,"/icon-theme.xml");
	mxmlDelete(tree);return 0;
}
