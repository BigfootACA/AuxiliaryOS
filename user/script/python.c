/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"script.h"
#include<py/compile.h>
#include<py/builtin.h>
#include<py/gc.h>
#include<py/objint.h>
#include<py/objlist.h>
#include<py/objstr.h>
#include<py/objtuple.h>
#include<py/runtime.h>
#include<py/stackctrl.h>
#include<errno.h>
#include<setjmp.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

typedef struct python_engine{
	script*owner;
	void*heap;
	bool initialized;
}python_engine;
typedef struct python_object{
	mp_obj_base_t base;
	script_object*object;
}python_object;
static python_engine*current;

static mp_obj_t python_finalizer(mp_obj_t self){
	python_object*o=MP_OBJ_TO_PTR(self);
	script_object_unref(o->object);o->object=NULL;
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(python_finalizer_obj,python_finalizer);
static const mp_rom_map_elem_t python_object_locals[]={
	{MP_ROM_QSTR(MP_QSTR___del__),MP_ROM_PTR(&python_finalizer_obj)},
};
static MP_DEFINE_CONST_DICT(python_object_dict,python_object_locals);
static MP_DEFINE_CONST_OBJ_TYPE(python_object_type,MP_QSTR_object,MP_TYPE_FLAG_NONE,
	locals_dict,&python_object_dict);

static ipcbus_value*python_read(mp_obj_t x,unsigned depth){
	ipcbus_value*volatile v=NULL;
	nlr_buf_t nlr;
	if(nlr_push(&nlr)){
		script_tree_free(v);
		nlr_jump(nlr.ret_val);
	}
	if(depth>SCRIPT_DEPTH)goto bad;
	if(x==mp_const_none)v=ipcbus_value_null();
	else if(mp_obj_is_bool(x))v=ipcbus_value_bool(x==mp_const_true);
	else if(mp_obj_is_type(x,&python_object_type)){
		script_object*o=((python_object*)MP_OBJ_TO_PTR(x))->object;
		v=o?script_object_value(o):NULL;
	}else if(mp_obj_is_int(x))v=ipcbus_value_int(mp_obj_get_int(x));
	else if(mp_obj_is_float(x))v=ipcbus_value_number(mp_obj_get_float(x));
	else if(mp_obj_is_str(x)){
		size_t len;
		const char*p=(const char*)mp_obj_str_get_data(x,&len);
		v=ipcbus_value_stringn(p,len);
	}else if(mp_obj_is_type(x,&mp_type_bytes)||mp_obj_is_type(x,&mp_type_bytearray)){
		mp_buffer_info_t buf;
		mp_get_buffer_raise(x,&buf,MP_BUFFER_READ);
		v=ipcbus_value_blob(buf.buf,buf.len);
	}else if(mp_obj_is_type(x,&mp_type_list)||mp_obj_is_type(x,&mp_type_tuple)){
		size_t n;
		mp_obj_t*items;
		mp_obj_get_array(x,&n,&items);
		if(!(v=ipcbus_value_array()))goto bad;
		for(size_t i=0;i<n;i++){
			ipcbus_value*item=python_read(items[i],depth+1);
			if(!item||script_tree_append(v,item)<0)goto bad;
		}
	}else if(mp_obj_is_type(x,&mp_type_dict)){
		mp_obj_dict_t*dict=MP_OBJ_TO_PTR(x);
		if(!(v=ipcbus_value_map()))goto bad;
		for(size_t i=0;i<dict->map.alloc;i++)if(mp_map_slot_is_filled(&dict->map,i)){
			mp_map_elem_t*e=dict->map.table+i;
			size_t len;
			if(!mp_obj_is_str(e->key))goto bad;
			const char*key=(const char*)mp_obj_str_get_data(e->key,&len);
			if(strlen(key)!=len)goto bad;
			ipcbus_value*item=python_read(e->value,depth+1);
			if(!item||script_tree_set(v,key,item)<0)goto bad;
		}
	}
	nlr_pop();
	return v;
bad:
	nlr_pop();script_tree_free(v);
	return NULL;
}

static mp_obj_t python_write(const ipcbus_value*v){
	bool b;
	int64_t n;
	double d;
	size_t len;
	const void*p;
	switch(ipcbus_value_type(v)){
		case IPCBUS_TYPE_NULL:return mp_const_none;
		case IPCBUS_TYPE_BOOL:ipcbus_value_as_bool(v,&b);return mp_obj_new_bool(b);
		case IPCBUS_TYPE_INTEGER:ipcbus_value_as_int(v,&n);return mp_obj_new_int_from_ll(n);
		case IPCBUS_TYPE_NUMBER:ipcbus_value_as_number(v,&d);return mp_obj_new_float(d);
		case IPCBUS_TYPE_STRING:p=ipcbus_value_as_string(v,&len);return mp_obj_new_str(p,len);
		case IPCBUS_TYPE_BLOB:p=ipcbus_value_as_blob(v,&len);return mp_obj_new_bytes(p,len);
		case IPCBUS_TYPE_FD:case IPCBUS_TYPE_SHM:{
			python_object*o=mp_obj_malloc_with_finaliser(python_object,&python_object_type);
			o->object=script_object_import(current->owner,v);
			if(!o->object)mp_raise_OSError(errno?errno:ENOMEM);
			return MP_OBJ_FROM_PTR(o);
		}
		case IPCBUS_TYPE_ARRAY:{
			mp_obj_t x=mp_obj_new_list(0,NULL);
			for(size_t i=0;i<ipcbus_value_count(v);i++)mp_obj_list_append(x,python_write(script_tree_at(v,i)));
			return x;
		}
		case IPCBUS_TYPE_MAP:{
			mp_obj_t x=mp_obj_new_dict(ipcbus_value_count(v));
			for(size_t i=0;i<ipcbus_value_count(v);i++){
				const char*key=ipcbus_value_key_at(v,i);
				mp_obj_dict_store(x,mp_obj_new_str(key,strlen(key)),python_write(script_tree_at(v,i)));
			}
			return x;
		}
		default:mp_raise_TypeError(MP_ERROR_TEXT("unsupported native value"));
	}
}

static int python_invoke(script_callback*c,const ipcbus_value*v){
	nlr_buf_t nlr;
	if(!nlr_push(&nlr)){
		mp_call_function_1(MP_OBJ_FROM_PTR(c->data),python_write(v));
		nlr_pop();return 0;
	}
	mp_obj_print_exception(&mp_plat_print,MP_OBJ_FROM_PTR(nlr.ret_val));
	return -1;
}
static void python_release(script_callback*c){ free(c); }

static mp_obj_t python_output(size_t n,const mp_obj_t*argv,FILE*out){
	script_value args[SCRIPT_ARGS]={0};
	nlr_buf_t nlr;
	volatile int error=0;
	if(n>SCRIPT_ARGS)mp_raise_OSError(E2BIG);
	if(nlr_push(&nlr)){
		for(size_t i=0;i<SCRIPT_ARGS;i++)script_value_free(args+i);
		nlr_jump(nlr.ret_val);
	}
	for(size_t i=0;i<n;i++){
		if(!(args[i].value=python_read(argv[i],0))){ error=EINVAL;goto done; }
	}
	if(script_print(args,n,out)<0)error=errno?errno:EIO;
done:
	for(size_t i=0;i<SCRIPT_ARGS;i++)script_value_free(args+i);
	nlr_pop();
	if(error)mp_raise_OSError(error);
	return mp_const_none;
}

static mp_obj_t python_print(size_t n,const mp_obj_t*argv){ return python_output(n,argv,stdout); }
static MP_DEFINE_CONST_FUN_OBJ_VAR(python_print_obj,0,python_print);

static mp_obj_t python_call(size_t n,const mp_obj_t*argv){
	script_value*args=calloc(SCRIPT_ARGS,sizeof(*args));
	script_value*out=calloc(1,sizeof(*out));
	mp_obj_t result=mp_const_none;
	nlr_buf_t nlr;
	int error=0;
	if(!args||!out){ free(args);free(out);mp_raise_OSError(ENOMEM); }
	if(nlr_push(&nlr)){
#ifdef SCRIPT_TEST
		if(script_test_fail_alloc(current->owner)){
			gc_unlock();script_test_set_fail_alloc(current->owner,false);
		}
#endif
		for(size_t i=0;i<SCRIPT_ARGS;i++)script_value_free(args+i);
		script_result_discard(out);free(args);free(out);nlr_jump(nlr.ret_val);
	}
	size_t len;
	const char*name=(const char*)mp_obj_str_get_data(argv[0],&len);
	if(!mp_obj_is_str(argv[0])||strlen(name)!=len){ error=EINVAL;goto done; }
	for(size_t i=1;i<n;i++){
		script_value*a=args+i-1;
		if(mp_obj_is_type(argv[i],&python_object_type)){
			a->object=((python_object*)MP_OBJ_TO_PTR(argv[i]))->object;
			script_object_ref(a->object);
			if(a->object)a->value=script_object_value(a->object);
		}else if(mp_obj_is_callable(argv[i])){
			a->callback=calloc(1,sizeof(*a->callback));
			if(!a->callback){ error=ENOMEM;goto done; }
			*a->callback=(script_callback){.refs=1,.data=MP_OBJ_TO_PTR(argv[i]),
				.invoke=python_invoke,.release=python_release};
		}else if(!(a->value=python_read(argv[i],0))){ error=EINVAL;goto done; }
	}
	if(script_call(current->owner,name,n-1,args,out)<0){ error=errno;goto done; }
	if(out->object){
#ifdef SCRIPT_TEST
		if(script_test_wrap(current->owner)){
			gc_lock();script_test_set_fail_alloc(current->owner,true);
		}
#endif
		python_object*o=mp_obj_malloc_with_finaliser(python_object,&python_object_type);
#ifdef SCRIPT_TEST
		if(script_test_fail_alloc(current->owner)){
			gc_unlock();script_test_set_fail_alloc(current->owner,false);
		}
#endif
		o->object=out->object;out->object=NULL;result=MP_OBJ_FROM_PTR(o);
	}else result=python_write(out->value);
done:
	for(size_t i=0;i<SCRIPT_ARGS;i++)script_value_free(args+i);
	script_result_discard(out);free(args);free(out);nlr_pop();
	if(error)mp_raise_OSError(error);
	return result;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(python_call_obj,1,SCRIPT_ARGS+1,python_call);

void gc_collect(void){
	jmp_buf regs;
	gc_collect_start();
	setjmp(regs);
	gc_collect_root((void**)&regs,((uintptr_t)MP_STATE_THREAD(stack_top)-(uintptr_t)&regs)/sizeof(void*));
	if(current)for(script_object*o=current->owner->objects;o;o=o->next)
		if(o->callback)gc_collect_root(&o->callback->data,1);
	gc_collect_end();
}

void mp_hal_stdout_tx_strn_cooked(const char*str,size_t len){ fwrite(str,1,len,stdout); }
void nlr_jump_fail(void*value){ (void)value;fputs("script: uncaught MicroPython exception\n",stderr);abort(); }
mp_import_stat_t mp_import_stat(const char*path){ (void)path;return MP_IMPORT_STAT_NO_EXIST; }
mp_lexer_t*mp_lexer_new_from_file(qstr path){ (void)path;mp_raise_OSError(ENOTSUP); }

static int python_init(script*s){
	python_engine*e=calloc(1,sizeof(*e));
	if(!e)return -1;
	s->engine=e;e->owner=s;current=e;
	if(!(e->heap=malloc(4*1024*1024)))return -1;
	mp_stack_set_limit(512*1024);
	gc_init(e->heap,(char*)e->heap+4*1024*1024);
	mp_init();e->initialized=true;
	nlr_buf_t nlr;
	if(nlr_push(&nlr)){ mp_obj_print_exception(&mp_plat_print,MP_OBJ_FROM_PTR(nlr.ret_val));return -1; }
	mp_obj_module_t*sys=MP_OBJ_TO_PTR(mp_obj_new_module(qstr_from_str("sys")));
	mp_obj_dict_store(MP_OBJ_FROM_PTR(sys->globals),MP_OBJ_NEW_QSTR(qstr_from_str("call")),MP_OBJ_FROM_PTR(&python_call_obj));
	mp_obj_dict_store(MP_OBJ_FROM_PTR(sys->globals),MP_OBJ_NEW_QSTR(qstr_from_str("null")),mp_const_none);
	mp_obj_dict_store(MP_OBJ_FROM_PTR(mp_globals_get()),MP_OBJ_NEW_QSTR(qstr_from_str("print")),MP_OBJ_FROM_PTR(&python_print_obj));
	nlr_pop();
	return 0;
}

static int python_eval(script*s,const char*src,size_t len,const char*name,bool repl){
	nlr_buf_t nlr;
	(void)s;
	if(!nlr_push(&nlr)){
		mp_lexer_t*lex=mp_lexer_new_from_str_len(qstr_from_str(name),src,len,0);
		mp_parse_tree_t tree=mp_parse(lex,repl?MP_PARSE_SINGLE_INPUT:MP_PARSE_FILE_INPUT);
		mp_obj_t fun=mp_compile(&tree,qstr_from_str(name),repl);
		mp_call_function_0(fun);nlr_pop();return 0;
	}
	mp_obj_print_exception(&mp_plat_print,MP_OBJ_FROM_PTR(nlr.ret_val));
	return -1;
}
static void python_destroy(script*s){
	python_engine*e=s->engine;
	if(!e)return;
	if(e->initialized){ gc_sweep_all();mp_deinit(); }
	free(e->heap);free(e);s->engine=NULL;current=NULL;
}
const script_engine script_python={"py",python_init,python_eval,NULL,python_destroy};
static const char*const python_aliases[]={"py","python"};
static const script_backend python_backend={
	.name="py",.aliases=python_aliases,.alias_count=sizeof(python_aliases)/sizeof(*python_aliases),
	.capabilities=SCRIPT_BACKEND_SANDBOXED,.engine=&script_python,
	.apis=NULL,.api_count=0,
};
REGISTER_SCRIPT_BACKEND(python,python_backend);
