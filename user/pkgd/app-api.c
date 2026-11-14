/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The application APIs a package script may call.
 *
 * A package runs as its own user and reaches the system only through the
 * few calls here: its own configuration namespace and one bounded HTTP
 * request. Everything else the script backend offers stays out of reach.
 */

#include"pkgd.h"
#include<gui/lvgl-script-ui.h>
#include<script/script.h>
#include<conf.h>
#include<http.h>
#include<ipcbus.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>

#define PKGD_APP_KEY_MAX 64U
#define PKGD_APP_HEADER_MAX 8U
#define PKGD_APP_HEADER_NAME_MAX 64U
#define PKGD_APP_BODY_MAX (64U*1024U)
#define PKGD_APP_RESPONSE_MAX (1024U*1024U)
#define PKGD_APP_TIMEOUT_MAX 30000U
#define PKGD_APP_ALLOWED_MAX PKGD_ADDRESS_COUNT_MAX

struct pkgd_app{
	int bus;
	char namespace[CONF_PATH_MAX];
	/* The manifest asked for the network and the system granted it. */
	bool network;
	const char*allowed[PKGD_APP_ALLOWED_MAX];
	size_t allowed_count;
};

typedef struct pkgd_app pkgd_app;

static pkgd_app*app_of(struct script*script){
	aux_lv_script_ui*ui=script_app_data(script);
	if(!ui)return NULL;
	return aux_lv_script_ui_host_data(ui);
}

/* A key names one value in the package namespace, not a path in it. */
static int app_key_check(const char*key){
	size_t length;
	if(!key){errno=EINVAL;return -1;}
	length=strlen(key);
	if(!length||length>=PKGD_APP_KEY_MAX){errno=EINVAL;return -1;}
	for(size_t index=0;index<length;index++){
		char letter=key[index];
		if((letter>='a'&&letter<='z')||(letter>='A'&&letter<='Z')||
		   (letter>='0'&&letter<='9')||letter=='_'||letter=='-'||letter=='.')
			continue;
		errno=EINVAL;
		return -1;
	}
	if(!strcmp(key,".")||!strcmp(key,"..")){errno=EINVAL;return -1;}
	return 0;
}

/* The value of a key, as the path the configuration service knows it by. */
static const char*app_key_path(const char*key,char*path,size_t size){
	size_t length;
	if(!key||(length=strlen(key))+2>size){errno=EINVAL;return NULL;}
	path[0]='/';
	memcpy(path+1,key,length+1);
	return path;
}

static const char*value_string(const script_value*value,size_t*length){
	size_t size=0;
	const char*text=ipcbus_value_as_string(value->value,&size);
	if(!text||strlen(text)!=size){errno=EINVAL;return NULL;}
	if(length)*length=size;
	return text;
}

/* A method is a word: no space, no control character, no end of line. */
static bool app_method_ok(const char*method){
	if(!method||!method[0])return false;
	for(const char*at=method;*at;at++){
		unsigned char letter=(unsigned char)*at;
		if((letter>='a'&&letter<='z')||(letter>='A'&&letter<='Z')||letter=='-')
			continue;
		return false;
	}
	return true;
}

/* The name of a header is a token and its value holds no control character. */
static bool app_header_name_ok(const char*name){
	if(!name||!name[0])return false;
	for(const char*at=name;*at;at++){
		unsigned char letter=(unsigned char)*at;
		if((letter>='a'&&letter<='z')||(letter>='A'&&letter<='Z')||
		   (letter>='0'&&letter<='9')||letter=='-'||letter=='_'||letter=='.')
			continue;
		return false;
	}
	return true;
}

/* The headers the client writes itself never come from a package. */
static bool app_header_reserved(const char*name){
	static const char*const names[]={
		"host","content-length","transfer-encoding","connection",NULL,
	};
	for(size_t index=0;names[index];index++)
		if(!strcasecmp(name,names[index]))return true;
	return false;
}

static bool app_header_value_ok(const char*value){
	if(!value)return false;
	for(const char*at=value;*at;at++){
		unsigned char letter=(unsigned char)*at;
		if(letter<0x20||letter>0x7e)return false;
	}
	return true;
}

static int app_conf_get(
	struct script*script,script_value*args,size_t count,script_value*result
){
	pkgd_app*app=app_of(script);
	const char*key;
	char path[PKGD_APP_KEY_MAX+2];
	ipcbus_value*value=NULL;
	(void)count;
	if(!app){errno=ENOENT;return -1;}
	if(!(key=value_string(args,NULL)))return -1;
	if(app_key_check(key)<0)return -1;
	if(!app_key_path(key,path,sizeof(path)))return -1;
	if(conf_get(app->bus,app->namespace,path,&value)<0){
		return -1;}
	result->value=value;
	return 0;
}

static int app_conf_set(
	struct script*script,script_value*args,size_t count,script_value*result
){
	pkgd_app*app=app_of(script);
	const char*key;
	char path[PKGD_APP_KEY_MAX+2];
	(void)count;(void)result;
	if(!app){errno=ENOENT;return -1;}
	if(!(key=value_string(args,NULL)))return -1;
	if(app_key_check(key)<0)return -1;
	if(!app_key_path(key,path,sizeof(path)))return -1;
	if(conf_set(app->bus,app->namespace,path,args[1].value)<0){
		return -1;}
	return 0;
}

static int app_conf_delete(
	struct script*script,script_value*args,size_t count,script_value*result
){
	pkgd_app*app=app_of(script);
	const char*key;
	char path[PKGD_APP_KEY_MAX+2];
	(void)count;(void)result;
	if(!app){errno=ENOENT;return -1;}
	if(!(key=value_string(args,NULL)))return -1;
	if(app_key_check(key)<0)return -1;
	if(!app_key_path(key,path,sizeof(path)))return -1;
	return conf_delete(app->bus,app->namespace,path);
}

/* Reads the request options: headers, body and the timeout. */
static int app_request_options(
	const ipcbus_value*options,http_request*request
){
	const ipcbus_value*headers,*body,*timeout;
	size_t count;
	if(!options)return 0;
	if(ipcbus_value_type(options)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
	headers=ipcbus_value_get(options,"headers");
	if(headers){
		if(ipcbus_value_type(headers)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
		count=ipcbus_value_count(headers);
		if(count>PKGD_APP_HEADER_MAX){errno=E2BIG;return -1;}
		if(!count)return 0;
		if(!(request->headers=calloc(count,sizeof(*request->headers))))return -1;
		request->header_count=count;
		for(size_t index=0;index<count;index++){
			const char*name=ipcbus_value_key_at(headers,index);
			const ipcbus_value*value=ipcbus_value_get(headers,name);
			const char*text=ipcbus_value_as_string(value,NULL);
			if(!name||!text||strlen(name)>=PKGD_APP_HEADER_NAME_MAX||
			   !app_header_name_ok(name)||!app_header_value_ok(text)||
			   app_header_reserved(name)){
				errno=EINVAL;return -1;
			}
			/* The same name twice is one header with two values. */
			for(size_t other=0;other<index;other++)
				if(!strcasecmp(name,request->headers[other].name)){
					errno=EINVAL;return -1;
				}
			request->headers[index].name=name;
			request->headers[index].value=text;
		}
	}
	body=ipcbus_value_get(options,"body");
	if(body){
		size_t length=0;
		const void*data=ipcbus_value_as_string(body,&length);
		if(!data)data=ipcbus_value_as_blob(body,&length);
		if(!data){errno=EINVAL;return -1;}
		if(length>PKGD_APP_BODY_MAX){errno=E2BIG;return -1;}
		request->body=data,request->body_length=length;
	}
	timeout=ipcbus_value_get(options,"timeout_ms");
	if(timeout){
		int64_t milliseconds=0;
		if(!ipcbus_value_as_int(timeout,&milliseconds)||milliseconds<0||
		   milliseconds>PKGD_APP_TIMEOUT_MAX){errno=EINVAL;return -1;}
		request->timeout_ms=(uint32_t)milliseconds;
	}
	return 0;
}

static int app_net_http(
	struct script*script,script_value*args,size_t count,script_value*result
){
	pkgd_app*app=app_of(script);
	const char*method,*url;
	http_request request={0};
	http_response response={0};
	ipcbus_value*answer=NULL;
	int rc=-1;

	if(!app){errno=ENOENT;return -1;}
	/*
	 * The manifest has to ask for the network and the system has to
	 * grant it: the daemon says which permissions the package has.
	 */
	if(!app->network){errno=EPERM;goto done;}
	if(!(method=value_string(args,NULL))||!(url=value_string(args+1,NULL)))
		goto done;
	if(!app_method_ok(method)||!url[0]){errno=EINVAL;goto done;}
	request.method=method,request.url=url;
	request.max_body=PKGD_APP_RESPONSE_MAX;
	request.allowed_addresses=app->allowed;
	request.allowed_address_count=app->allowed_count;
	if(count>2&&args[2].value&&ipcbus_value_type(args[2].value)!=IPCBUS_TYPE_NULL){
		if(app_request_options(args[2].value,&request)<0)goto done;
	}
	if(http_perform(&request,&response)<0)goto done;
	if(!(answer=ipcbus_value_map()))goto done;
	if(ipcbus_value_set(answer,"status",ipcbus_value_int(response.status))<0||
	   ipcbus_value_set(answer,"body",ipcbus_value_stringn(response.body?
		response.body:"",response.body_length))<0)
		goto done;
	result->value=answer;
	answer=NULL;
	rc=0;
done:
	if(rc<0)fprintf(stderr,"app_net_http: failed errno=%d %s\n",errno,strerror(errno));
	free(request.headers);
	ipcbus_value_free(answer);
	http_response_free(&response);
	return rc;
}

static const script_api app_apis[]={
	{"conf.get","s",'v',app_conf_get},
	{"conf.set","sv",'-',app_conf_set},
	{"conf.delete","s",'-',app_conf_delete},
	{"net.http","svv?",'v',app_net_http},
};

/*
 * The table of the calls a package may make. The call that reaches the
 * network is in it for every package, but it refuses to work unless the
 * manifest of the package asked for the network and the system granted it
 * to the package, so a package without that permission never gets out.
 */
const script_api*pkgd_app_api_table(size_t*count){
	if(count)*count=sizeof(app_apis)/sizeof(*app_apis);
	return app_apis;
}

/* The list of the addresses, one per name. */
static int app_allowed_set(pkgd_app*app,const char*text){
	const char*at=text;
	while(at&&*at){
		const char*stop=strchr(at,',');
		size_t length=stop?(size_t)(stop-at):strlen(at);
		if(length&&length<PKGD_ADDRESS_MAX&&
		   app->allowed_count<PKGD_APP_ALLOWED_MAX){
			char*copy=malloc(length+1);
			if(!copy)return -1;
			memcpy(copy,at,length);
			copy[length]=0;
			app->allowed[app->allowed_count++]=copy;
		}
		if(!stop)break;
		at=stop+1;
	}
	return 0;
}

int pkgd_app_open(const char*id,bool network,const char*allowed,pkgd_app**app){
	pkgd_app*created;
	size_t length;
	if(!id||!app){errno=EINVAL;return -1;}
	length=strlen(id);
	if(!length||length>PKGD_APP_ID_MAX){errno=EINVAL;return -1;}
	for(size_t index=0;index<length;index++){
		char letter=id[index];
		if((letter>='a'&&letter<='z')||(letter>='A'&&letter<='Z')||
		   (letter>='0'&&letter<='9')||letter=='_'||letter=='-'||letter=='.')
			continue;
		errno=EINVAL;
		return -1;
	}
	if(!(created=calloc(1,sizeof(*created))))return -1;
	if((created->bus=ipcbus_create())<0){
		free(created);
		return -1;
	}
	if(snprintf(created->namespace,sizeof(created->namespace),"app/%s",id)>=
		(int)sizeof(created->namespace)){
		ipcbus_destroy(created->bus);
		free(created);
		errno=ENAMETOOLONG;
		return -1;
	}
	created->network=network;
	if(allowed&&app_allowed_set(created,allowed)<0){
		pkgd_app_close(created);
		return -1;
	}
	*app=created;
	return 0;
}

void pkgd_app_close(pkgd_app*app){
	if(!app)return;
	for(size_t index=0;index<app->allowed_count;index++)
		free((char*)app->allowed[index]);
	if(app->bus>=0)ipcbus_destroy(app->bus);
	free(app);
}
