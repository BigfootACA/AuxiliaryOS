/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"script.h"
#include<script-sys.h>
#include<tinycc/upstream/libtcc.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<math.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

struct sys_value{
	sys_value*next;
	unsigned refs;
	script_value value;
};
struct sys_context{
	script*owner;
	TCCState*compiler;
	sys_value*values;
	bool evaluated,destroying;
};
typedef struct c_callback{
	script_callback base;
	sys_context*context;
	sys_function function;
	void*userdata;
	void(*destroy)(void*);
}c_callback;

static bool c_valid(sys_context*c,const sys_value*v){
	if(c&&v)for(sys_value*p=c->values;p;p=p->next)if(p==v)return true;
	errno=EINVAL;return false;
}

static sys_value*c_wrap(sys_context*c,script_value*value){
	sys_value*v=calloc(1,sizeof(*v));
	if(!v){ errno=ENOMEM;return NULL; }
	if(!value->object&&(ipcbus_value_type(value->value)==IPCBUS_TYPE_FD||
		ipcbus_value_type(value->value)==IPCBUS_TYPE_SHM)){
		script_object*object=script_object_import(c->owner,value->value);
		if(!object){
			int error=errno?errno:ENOMEM;
			free(v);errno=error;return NULL;
		}
		script_tree_free(value->value);value->value=NULL;value->object=object;
	}
	v->refs=1;v->value=*value;v->next=c->values;c->values=v;
	*value=(script_value){0};
	return v;
}

static sys_value*c_value(sys_context*c,ipcbus_value*value){
	if(!value){ if(!errno)errno=ENOMEM;return NULL; }
	if(!c||c->destroying){ script_tree_free(value);errno=EINVAL;return NULL; }
	script_value owned={.value=value};
	sys_value*v=c_wrap(c,&owned);
	int error=errno;
	script_value_free(&owned);errno=error;
	return v;
}

static int c_retain(sys_context*c,sys_value*v){
	if(!c_valid(c,v))return -EINVAL;
	if(v->refs==UINT_MAX)return -EOVERFLOW;
	v->refs++;return 0;
}

static int c_drop(sys_context*c,sys_value*v){
	if(!c_valid(c,v))return -EINVAL;
	if(--v->refs)return 0;
	sys_value**p=&c->values;
	while(*p!=v)p=&(*p)->next;
	*p=v->next;
	script_value_free(&v->value);free(v);
	return 0;
}

static ipcbus_value*c_tree(sys_context*c,const sys_value*v){
	if(!c_valid(c,v))return NULL;
	if(v->value.object)return script_object_value(v->value.object);
	if(!v->value.value){ errno=EINVAL;return NULL; }
	return script_tree_clone(v->value.value);
}

static sys_value*c_null(sys_context*c){ return c_value(c,ipcbus_value_null()); }
static sys_value*c_bool(sys_context*c,bool b){ return c_value(c,ipcbus_value_bool(b)); }
static sys_value*c_int(sys_context*c,int64_t n){ return c_value(c,ipcbus_value_int(n)); }
static sys_value*c_number(sys_context*c,double n){ return c_value(c,ipcbus_value_number(n)); }
static sys_value*c_array(sys_context*c){ return c_value(c,ipcbus_value_array()); }
static sys_value*c_map(sys_context*c){ return c_value(c,ipcbus_value_map()); }
static sys_value*c_string(sys_context*c,const char*p,size_t n){
	if((!p&&n)||n>16*1024*1024){ errno=EINVAL;return NULL; }
	errno=0;
	ipcbus_value*v=ipcbus_value_stringn(p?p:"",n);
	if(!v){ if(!errno)errno=EILSEQ;return NULL; }
	return c_value(c,v);
}
static sys_value*c_buffer(sys_context*c,const void*p,size_t n){
	if((!p&&n)||n>16*1024*1024){ errno=EINVAL;return NULL; }
	return c_value(c,ipcbus_value_blob(p?p:"",n));
}

static sys_type c_type(sys_context*c,const sys_value*v){
	if(!c_valid(c,v))return SYS_INVALID;
	if(v->value.object)return SYS_RESOURCE;
	if(v->value.callback)return SYS_CALLBACK;
	switch(ipcbus_value_type(v->value.value)){
		case IPCBUS_TYPE_NULL:return SYS_NULL;
		case IPCBUS_TYPE_BOOL:return SYS_BOOL;
		case IPCBUS_TYPE_INTEGER:return SYS_INTEGER;
		case IPCBUS_TYPE_NUMBER:return SYS_NUMBER;
		case IPCBUS_TYPE_STRING:return SYS_STRING;
		case IPCBUS_TYPE_BLOB:return SYS_BUFFER;
		case IPCBUS_TYPE_ARRAY:return SYS_ARRAY;
		case IPCBUS_TYPE_MAP:return SYS_MAP;
		default:return SYS_INVALID;
	}
}

static int c_as_bool(sys_context*c,const sys_value*v,bool*out){
	return c_valid(c,v)&&out&&ipcbus_value_as_bool(v->value.value,out)?0:-EINVAL;
}
static int c_as_int(sys_context*c,const sys_value*v,int64_t*out){
	return c_valid(c,v)&&out&&ipcbus_value_as_int(v->value.value,out)?0:-EINVAL;
}
static int c_as_number(sys_context*c,const sys_value*v,double*out){
	return c_valid(c,v)&&out&&ipcbus_value_as_number(v->value.value,out)?0:-EINVAL;
}
static int c_bytes(sys_context*c,const sys_value*v,const void**out,size_t*n){
	if(!c_valid(c,v)||!out||!n)return -EINVAL;
	const void*p=ipcbus_value_as_string(v->value.value,n);
	if(!p)p=ipcbus_value_as_blob(v->value.value,n);
	if(!p)return -EINVAL;
	*out=p;return 0;
}
static size_t c_count(sys_context*c,const sys_value*v){
	return c_valid(c,v)?ipcbus_value_count(v->value.value):0;
}
static sys_value*c_at(sys_context*c,const sys_value*v,size_t i){
	if(!c_valid(c,v))return NULL;
	ipcbus_value*item=ipcbus_value_at(v->value.value,i);
	if(!item){ errno=EINVAL;return NULL; }
	return c_value(c,script_tree_clone(item));
}
static sys_value*c_get(sys_context*c,const sys_value*v,const char*key){
	if(!c_valid(c,v)||!key){ errno=EINVAL;return NULL; }
	ipcbus_value*item=ipcbus_value_get(v->value.value,key);
	if(!item){ errno=ENOENT;return NULL; }
	return c_value(c,script_tree_clone(item));
}
static const char*c_key(sys_context*c,const sys_value*v,size_t i){
	if(!c_valid(c,v))return NULL;
	const char*key=ipcbus_value_key_at(v->value.value,i);
	if(!key)errno=EINVAL;
	return key;
}

static int c_insert(sys_context*c,sys_value*v,const char*key,const sys_value*item){
	if(!c_valid(c,v))return -EINVAL;
	ipcbus_type type=ipcbus_value_type(v->value.value);
	if(type!=(key?IPCBUS_TYPE_MAP:IPCBUS_TYPE_ARRAY))return -EINVAL;
	ipcbus_value*copy=c_tree(c,item);
	if(!copy)return -(errno?errno:ENOMEM);
	if(!script_serializable(copy,1)){ script_tree_free(copy);return -EOVERFLOW; }
	int rc=key?script_tree_set(v->value.value,key,copy):script_tree_append(v->value.value,copy);
	return rc<0?-(errno?errno:ENOMEM):0;
}
static int c_append(sys_context*c,sys_value*v,const sys_value*item){ return c_insert(c,v,NULL,item); }
static int c_set(sys_context*c,sys_value*v,const char*key,const sys_value*item){
	return key?c_insert(c,v,key,item):-EINVAL;
}

static int c_invoke(script_callback*base,const ipcbus_value*event){
	c_callback*cb=(c_callback*)base;
	sys_value*v=c_value(cb->context,script_tree_clone(event));
	if(!v)return -1;
	int rc=cb->function(cb->context,v,cb->userdata);
	c_drop(cb->context,v);
	if(rc)fprintf(stderr,"script: C callback failed (%d)\n",rc);
	return rc?-1:0;
}
static void c_release(script_callback*base){
	c_callback*cb=(c_callback*)base;
	if(cb->destroy)cb->destroy(cb->userdata);
	free(cb);
}
static sys_value*c_callback_new(sys_context*c,sys_function fn,void*data,void(*destroy)(void*)){
	if(!c||c->destroying||!fn){ errno=EINVAL;return NULL; }
	c_callback*cb=calloc(1,sizeof(*cb));
	if(!cb)return NULL;
	cb->base=(script_callback){.refs=1,.invoke=c_invoke,.release=c_release};
	cb->context=c;cb->function=fn;cb->userdata=data;
	script_value owned={.callback=&cb->base};
	sys_value*v=c_wrap(c,&owned);
	if(v)cb->destroy=destroy;
	int error=errno;
	script_value_free(&owned);errno=error;
	return v;
}

static int c_call(sys_context*c,const char*name,size_t n,sys_value*const*argv,sys_value**out){
	script_value args[SCRIPT_ARGS]={0},result={0};
	int rc=-EINVAL;
	if(!out)return rc;
	*out=NULL;
	if(!c||c->destroying||!name||n>SCRIPT_ARGS||(n&&!argv))return rc;
	for(size_t i=0;i<n;i++){
		if(!c_valid(c,argv[i]))goto done;
		script_value*v=&argv[i]->value;
		if(v->object){
			/* Timers and closed handles have no serializable descriptor. */
			args[i].value=script_object_value(v->object);
			if(!args[i].value&&errno!=EINVAL){ rc=-(errno?errno:ENOMEM);goto done; }
		}
		else if(v->value){
			if(!(args[i].value=c_tree(c,argv[i]))){ rc=-(errno?errno:ENOMEM);goto done; }
		}
		args[i].object=v->object;script_object_ref(args[i].object);
		args[i].callback=v->callback;script_callback_ref(args[i].callback);
	}
	if(script_call(c->owner,name,n,args,&result)<0){ rc=-(errno?errno:EIO);goto done; }
#ifdef SCRIPT_TEST
	if(result.object&&script_test_wrap(c->owner)){ rc=-ENOMEM;goto done; }
#endif
	*out=c_wrap(c,&result);
	rc=*out?0:-(errno?errno:ENOMEM);
done:
	for(size_t i=0;i<n;i++)script_value_free(args+i);
	script_result_discard(&result);
	return rc;
}

static const sys_api_v1 c_api={
	.version=SYS_ABI_VERSION,.size=sizeof(sys_api_v1),.call=c_call,
	.null=c_null,.boolean=c_bool,.integer=c_int,.number=c_number,
	.string=c_string,.buffer=c_buffer,.array=c_array,.map=c_map,.callback=c_callback_new,
	.retain=c_retain,.drop=c_drop,.type=c_type,.as_bool=c_as_bool,.as_integer=c_as_int,
	.as_number=c_as_number,.bytes=c_bytes,.count=c_count,.at=c_at,.get=c_get,.key=c_key,
	.append=c_append,.set=c_set,
};

static void c_error(void*data,const char*message){
	(void)data;fprintf(stderr,"script: %s\n",message);
}

static int c_init(script*s){
	sys_context*c=calloc(1,sizeof(*c));
	if(!c)return -1;
	c->owner=s;s->engine=c;
	if(!(c->compiler=tcc_new()))return -1;
	tcc_set_error_func(c->compiler,c,c_error);
	if(tcc_set_options(c->compiler,"-nostdlib -nostdinc -std=c11")<0)return -1;
	tcc_define_symbol(c->compiler,"USER","1");
	tcc_add_sysinclude_path(c->compiler,"/usr/lib/script/include");
	return tcc_set_output_type(c->compiler,TCC_OUTPUT_MEMORY);
}

static int c_eval(script*s,const char*source,size_t len,const char*name,bool repl){
	sys_context*c=s->engine;
	TCCState*t=c->compiler;
	int(*entry)(sys_context*);
	(void)name;
	if(repl||c->evaluated||memchr(source,0,len)){ errno=EINVAL;return -1; }
	c->evaluated=true;
	char*text=malloc(len+1);
	if(!text)return -1;
	memcpy(text,source,len);text[len]=0;
	int rc=tcc_compile_string(t,text);free(text);
	if(rc<0)return -1;
#define C_SYMBOL(symbol) if(tcc_add_symbol(t,#symbol,(const void*)&symbol)<0)return -1
	C_SYMBOL(malloc);C_SYMBOL(calloc);C_SYMBOL(realloc);C_SYMBOL(free);
	C_SYMBOL(abort);
	C_SYMBOL(memcpy);C_SYMBOL(memmove);C_SYMBOL(memset);C_SYMBOL(memcmp);C_SYMBOL(memchr);
	C_SYMBOL(strlen);C_SYMBOL(strcmp);C_SYMBOL(strncmp);C_SYMBOL(strcpy);C_SYMBOL(strdup);
	C_SYMBOL(printf);C_SYMBOL(fprintf);C_SYMBOL(snprintf);C_SYMBOL(vsnprintf);
	C_SYMBOL(puts);C_SYMBOL(fputs);C_SYMBOL(fopen);C_SYMBOL(fclose);C_SYMBOL(fread);C_SYMBOL(fwrite);
	C_SYMBOL(fflush);C_SYMBOL(stderr);C_SYMBOL(stdout);C_SYMBOL(stdin);
	C_SYMBOL(strtol);C_SYMBOL(strtoll);C_SYMBOL(strtoul);C_SYMBOL(strtoull);C_SYMBOL(strtod);
	C_SYMBOL(strerror);C_SYMBOL(__errno_location);C_SYMBOL(__assert_fail);
	C_SYMBOL(fcntl);C_SYMBOL(getenv);
	C_SYMBOL(sqrt);C_SYMBOL(sin);C_SYMBOL(cos);C_SYMBOL(floor);C_SYMBOL(ceil);C_SYMBOL(pow);
#undef C_SYMBOL
	if(tcc_add_symbol(t,"sys",&c_api)<0||tcc_add_file(t,"/usr/lib/script/libtcc1.a")<0||
		tcc_relocate(t)<0)return -1;
	entry=tcc_get_symbol(t,"script_main");
	if(!entry){ fputs("script: C source needs script_main(sys_context*)\n",stderr);return -1; }
	rc=entry(c);
	if(rc)fprintf(stderr,"script: C entry failed (%d)\n",rc);
	return rc?-1:0;
}

static void c_destroy(script*s){
	sys_context*c=s->engine;
	if(!c)return;
	c->destroying=true;
	while(c->values){ c->values->refs=1;c_drop(c,c->values); }
	if(c->compiler)tcc_delete(c->compiler);
	free(c);s->engine=NULL;
}
const script_engine script_c={"c",c_init,c_eval,NULL,c_destroy};
static const char*const c_aliases[]={"c"};
static const script_backend c_backend={
	.name="c",.aliases=c_aliases,.alias_count=sizeof(c_aliases)/sizeof(*c_aliases),
	.capabilities=SCRIPT_BACKEND_NATIVE|SCRIPT_BACKEND_SOURCE,.engine=&script_c,
	.apis=NULL,.api_count=0,
};
REGISTER_SCRIPT_BACKEND(c,c_backend);
