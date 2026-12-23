/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"script.h"
#include<quickjs.h>
#include<errno.h>
#include<limits.h>
#include<math.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

typedef struct js_rejection{
	struct js_rejection*next;
	JSValue promise,reason;
}js_rejection;
typedef struct js_engine{
	script*owner;
	JSRuntime*runtime;
	JSContext*context;
	JSClassID resource,plain;
	js_rejection*rejections;
}js_engine;
typedef struct js_callback{
	script_callback base;
	js_engine*engine;
	JSValue function;
}js_callback;
typedef union js_allocation{
	long double alignment;
	size_t size;
}js_allocation;

static void*qjs_malloc(void*opaque,size_t size){
	js_allocation*p;
	(void)opaque;
	if(size>SIZE_MAX-sizeof(*p)||!(p=malloc(sizeof(*p)+size)))return NULL;
	p->size=size;
	return p+1;
}
static void qjs_free(void*opaque,void*ptr){ (void)opaque;if(ptr)free((js_allocation*)ptr-1); }
static void*qjs_calloc(void*opaque,size_t count,size_t size){
	if(size&&count>SIZE_MAX/size)return NULL;
	void*p=qjs_malloc(opaque,count*size);
	if(p)memset(p,0,count*size);
	return p;
}
static void*qjs_realloc(void*opaque,void*ptr,size_t size){
	if(!ptr)return qjs_malloc(opaque,size);
	if(!size){ qjs_free(opaque,ptr);return NULL; }
	js_allocation*p;
	if(size>SIZE_MAX-sizeof(*p)||!(p=realloc((js_allocation*)ptr-1,sizeof(*p)+size)))return NULL;
	p->size=size;
	return p+1;
}
static size_t js_usable(const void*ptr){ return ptr?((const js_allocation*)ptr-1)->size:0; }

static void js_error(JSContext*c){
	JSValue e=JS_GetException(c);
	const char*p=JS_ToCString(c,e);
	fprintf(stderr,"script: %s\n",p?p:"JavaScript exception");
	JS_FreeCString(c,p);
	if(JS_IsObject(e)){
		JSValue stack=JS_GetPropertyStr(c,e,"stack");
		if(JS_IsString(stack)){
			p=JS_ToCString(c,stack);
			if(p)fputs(p,stderr);
			JS_FreeCString(c,p);
		}
		JS_FreeValue(c,stack);
	}
	JS_FreeValue(c,e);
}

static void js_rejected(JSContext*c,JSValueConst promise,JSValueConst reason,bool handled,void*data){
	js_engine*e=data;
	js_rejection**p=&e->rejections;
	while(*p&&!JS_IsStrictEqual(c,(*p)->promise,promise))p=&(*p)->next;
	if(*p){
		if(handled){
			js_rejection*r=*p;*p=r->next;
			JS_FreeValue(c,r->promise);JS_FreeValue(c,r->reason);free(r);
		}
	}else if(!handled){
		js_rejection*r=malloc(sizeof(*r));
		if(!r){ e->owner->failed=true;fputs("script: cannot track promise rejection\n",stderr);return; }
		*r=(js_rejection){.promise=JS_DupValue(c,promise),.reason=JS_DupValue(c,reason)};
		*p=r;
	}
}

static ipcbus_value*js_read(JSContext*c,JSValueConst x,unsigned depth){
	ipcbus_value*v=NULL;
	if(depth>SCRIPT_DEPTH)goto bad;
	if(JS_IsNull(x)||JS_IsUndefined(x))return ipcbus_value_null();
	if(JS_IsBool(x))return ipcbus_value_bool(JS_ToBool(c,x));
	if(JS_IsBigInt(c,x)){
		int64_t n;
		if(JS_ToBigInt64(c,&n,x)<0)return NULL;
		JSValue back=JS_NewBigInt64(c,n);
		bool same=JS_IsStrictEqual(c,x,back);
		JS_FreeValue(c,back);
		if(!same)goto bad;
		return ipcbus_value_int(n);
	}
	if(JS_IsNumber(x)){
		double n;
		if(JS_ToFloat64(c,&n,x)<0)return NULL;
		if(isfinite(n)&&!(n==0&&signbit(n))&&n>=-9007199254740991.0&&n<=9007199254740991.0&&floor(n)==n)
			return ipcbus_value_int((int64_t)n);
		return ipcbus_value_number(n);
	}
	if(JS_IsString(x)){
		size_t n;
		const char*p=JS_ToCStringLen(c,&n,x);
		if(p)v=ipcbus_value_stringn(p,n);
		JS_FreeCString(c,p);
		return v;
	}
	if(JS_IsArrayBuffer(x)){
		size_t n;
		uint8_t*p=JS_GetArrayBuffer(c,&n,x);
		if(!p&&JS_HasException(c))return NULL;
		return ipcbus_value_blob(p,n);
	}
	if(JS_GetTypedArrayType(x)>=0){
		size_t offset,len,size,n;
		JSValue buffer=JS_GetTypedArrayBuffer(c,x,&offset,&len,&size);
		if(JS_IsException(buffer))return NULL;
		uint8_t*p=JS_GetArrayBuffer(c,&n,buffer);
		if(!JS_HasException(c)&&offset<=n&&len<=n-offset)v=ipcbus_value_blob(p?p+offset:NULL,len);
		JS_FreeValue(c,buffer);
		return v;
	}
	if(JS_IsArray(x)){
		JSValue length=JS_GetPropertyStr(c,x,"length");
		uint32_t n;
		int rc=JS_ToUint32(c,&n,length);
		JS_FreeValue(c,length);
		if(rc<0||n>1000000)goto bad;
		if(!(v=ipcbus_value_array()))return NULL;
		for(uint32_t i=0;i<n;i++){
			JSValue item=JS_GetPropertyUint32(c,x,i);
			ipcbus_value*a=JS_IsException(item)?NULL:js_read(c,item,depth+1);
			JS_FreeValue(c,item);
			if(!a||script_tree_append(v,a)<0)goto fail;
		}
		return v;
	}
	if(JS_IsObject(x)&&!JS_IsFunction(c,x)){
		js_engine*e=JS_GetContextOpaque(c);
		script_object*o=JS_GetOpaque(x,e->resource);
		if(o)return script_object_value(o);
		JSPropertyEnum*props=NULL;
		uint32_t n=0;
		if(JS_GetClassID(x)!=e->plain)goto bad;
		if(JS_GetOwnPropertyNames(c,&props,&n,x,JS_GPN_STRING_MASK|JS_GPN_ENUM_ONLY)<0)return NULL;
		v=ipcbus_value_map();
		for(uint32_t i=0;v&&i<n;i++){
			JSValue key=JS_AtomToString(c,props[i].atom);
			size_t len;
			const char*p=JS_ToCStringLen(c,&len,key);
			JSValue item=JS_GetProperty(c,x,props[i].atom);
			ipcbus_value*a=p&&strlen(p)==len&&!JS_IsException(item)?js_read(c,item,depth+1):NULL;
			int rc=a?script_tree_set(v,p,a):-1;
			JS_FreeValue(c,item);JS_FreeCString(c,p);JS_FreeValue(c,key);
			if(rc<0){ script_tree_free(v);v=NULL; }
		}
		JS_FreePropertyEnum(c,props,n);
		if(v)return v;
		goto bad;
	}
bad:
	if(!JS_HasException(c))JS_ThrowTypeError(c,"unsupported value or excessive nesting");
fail:
	script_tree_free(v);
	return NULL;
}

static int js_output(JSContext*c,int argc,JSValueConst*argv,FILE*out){
	script_value args[SCRIPT_ARGS]={0};
	int error=0;
	if(argc>SCRIPT_ARGS){ errno=E2BIG;return -1; }
	for(int i=0;i<argc;i++){
		if(!(args[i].value=js_read(c,argv[i],0))){ error=errno?errno:EINVAL;goto done; }
	}
	if(script_print(args,argc,out)<0)error=errno?errno:EIO;
done:
	for(int i=0;i<SCRIPT_ARGS;i++)script_value_free(args+i);
	return error? -1:0;
}

static JSValue js_print(JSContext*c,JSValueConst self,int argc,JSValueConst*argv){
	(void)self;
	if(js_output(c,argc,argv,stdout)<0)return JS_ThrowInternalError(c,"print failed");
	return JS_UNDEFINED;
}

static JSValue js_console_error(JSContext*c,JSValueConst self,int argc,JSValueConst*argv){
	(void)self;
	if(js_output(c,argc,argv,stderr)<0)return JS_ThrowInternalError(c,"console.error failed");
	return JS_UNDEFINED;
}

static int js_set_function(JSContext*c,JSValue obj,const char*name,JSCFunction*function){
	JSValue value=JS_NewCFunction(c,function,name,1);
	return JS_SetPropertyStr(c,obj,name,value)<0? -1:0;
}

static JSValue js_write(JSContext*c,const ipcbus_value*v){
	bool b;
	int64_t n;
	double d;
	size_t len;
	const void*p;
	switch(ipcbus_value_type(v)){
		case IPCBUS_TYPE_NULL:return JS_NULL;
		case IPCBUS_TYPE_BOOL:ipcbus_value_as_bool(v,&b);return JS_NewBool(c,b);
		case IPCBUS_TYPE_INTEGER:
			ipcbus_value_as_int(v,&n);
			return n>=-9007199254740991LL&&n<=9007199254740991LL?JS_NewInt64(c,n):JS_NewBigInt64(c,n);
		case IPCBUS_TYPE_NUMBER:ipcbus_value_as_number(v,&d);return JS_NewFloat64(c,d);
		case IPCBUS_TYPE_STRING:p=ipcbus_value_as_string(v,&len);return JS_NewStringLen(c,p,len);
		case IPCBUS_TYPE_BLOB:p=ipcbus_value_as_blob(v,&len);return JS_NewArrayBufferCopy(c,p,len);
		case IPCBUS_TYPE_FD:case IPCBUS_TYPE_SHM:{
			js_engine*e=JS_GetContextOpaque(c);
			script_object*o=script_object_import(e->owner,v);
			if(!o)return JS_ThrowInternalError(c,"%s",strerror(errno));
			JSValue x=JS_NewObjectClass(c,e->resource);
			if(JS_IsException(x))script_object_unref(o);
			else JS_SetOpaque(x,o);
			return x;
		}
		case IPCBUS_TYPE_ARRAY:case IPCBUS_TYPE_MAP:{
			bool array=ipcbus_value_type(v)==IPCBUS_TYPE_ARRAY;
			JSValue x=array?JS_NewArray(c):JS_NewObjectProto(c,JS_NULL);
			if(JS_IsException(x))return x;
			for(size_t i=0;i<ipcbus_value_count(v);i++){
				JSValue item=js_write(c,script_tree_at(v,i));
				if(JS_IsException(item)){ JS_FreeValue(c,x);return item; }
				int rc=array?JS_SetPropertyUint32(c,x,i,item):
					JS_SetPropertyStr(c,x,ipcbus_value_key_at(v,i),item);
				if(rc<0){ JS_FreeValue(c,x);return JS_EXCEPTION; }
			}
			return x;
		}
		default:return JS_ThrowTypeError(c,"unsupported native value");
	}
}

/* What this throws is not caught by the script. */
static int js_interrupt(JSRuntime*runtime,void*data){
	const js_engine*e=data;
	(void)runtime;
	return script_overdue(e->owner);
}

static int js_invoke_result(script_callback*base,const ipcbus_value*v,ipcbus_value**out){
	js_callback*cb=(js_callback*)base;
	JSContext*c=cb->engine->context;
	JSValue arg=js_write(c,v),ret=JS_EXCEPTION;
	if(!JS_IsException(arg))ret=JS_Call(c,cb->function,JS_UNDEFINED,1,&arg);
	JS_FreeValue(c,arg);
	bool failed=JS_IsException(ret);
	if(!failed&&out&&!(*out=js_read(c,ret,0)))failed=true;
	JS_FreeValue(c,ret);
	if(failed)js_error(c);
	return failed?-1:0;
}

static int js_invoke(script_callback*base,const ipcbus_value*v){
	return js_invoke_result(base,v,NULL);
}

static void js_release(script_callback*base){
	js_callback*cb=(js_callback*)base;
	JS_FreeValue(cb->engine->context,cb->function);
	free(cb);
}

static JSValue js_call(JSContext*c,JSValueConst self,int argc,JSValueConst*argv){
	js_engine*e=JS_GetContextOpaque(c);
	script_value args[SCRIPT_ARGS]={0},out={0};
	JSValue result=JS_EXCEPTION;
	const char*name=NULL;
	int error=0;
	(void)self;
	if(argc<1||argc>SCRIPT_ARGS+1||!JS_IsString(argv[0]))return JS_ThrowTypeError(c,"call(name, arguments...)");
	size_t len;
	name=JS_ToCStringLen(c,&len,argv[0]);
	if(!name)return JS_EXCEPTION;
	if(strlen(name)!=len){ error=EINVAL;goto done; }
	for(int i=1;i<argc;i++){
		script_value*a=args+i-1;
		if((a->object=JS_GetOpaque(argv[i],e->resource))){
			script_object_ref(a->object);a->value=script_object_value(a->object);
		}
		else if(JS_IsFunction(c,argv[i])){
			js_callback*cb=calloc(1,sizeof(*cb));
			if(!cb){ error=ENOMEM;goto done; }
			cb->base=(script_callback){.refs=1,.invoke=js_invoke,
				.invoke_result=js_invoke_result,.release=js_release};
			cb->engine=e;cb->function=JS_DupValue(c,argv[i]);a->callback=&cb->base;
		}else if(!(a->value=js_read(c,argv[i],0)))goto done;
	}
	if(script_call(e->owner,name,argc-1,args,&out)<0){ error=errno;goto done; }
	if(out.object){
#ifdef SCRIPT_TEST
		bool fail=script_test_wrap(e->owner);
		if(fail)JS_SetMemoryLimit(e->runtime,1);
#endif
		result=JS_NewObjectClass(c,e->resource);
#ifdef SCRIPT_TEST
		if(fail)JS_SetMemoryLimit(e->runtime,32*1024*1024);
#endif
		if(!JS_IsException(result)){
			JS_SetOpaque(result,out.object);out.object=NULL;
		}
	}else result=js_write(c,out.value);
done:
	for(int i=0;i<SCRIPT_ARGS;i++)script_value_free(args+i);
	script_result_discard(&out);JS_FreeCString(c,name);
	if(error){
		JSValue ex=JS_NewError(c);
		if(JS_IsException(ex))return ex;
		JSValue message=JS_NewString(c,script_error_text(e->owner,error));
		if(JS_IsException(message)){ JS_FreeValue(c,ex);return message; }
		if(JS_SetPropertyStr(c,ex,"message",message)<0||
		   JS_SetPropertyStr(c,ex,"errno",JS_NewInt32(c,error))<0){
			JS_FreeValue(c,ex);return JS_EXCEPTION;
		}
		return JS_Throw(c,ex);
	}
	if(JS_IsException(result)&&!JS_HasException(c))return JS_ThrowOutOfMemory(c);
	return result;
}

static JSValue js_import(JSContext*c,JSValueConst self,int argc,JSValueConst*argv){
	js_engine*e=JS_GetContextOpaque(c);
	const char*path;
	size_t length;
	int error;
	(void)self;
	if(argc!=1||!JS_IsString(argv[0]))
		return JS_ThrowTypeError(c,"import(path)");
	path=JS_ToCStringLen(c,&length,argv[0]);
	if(!path)return JS_EXCEPTION;
	if(strlen(path)!=length){JS_FreeCString(c,path);return JS_ThrowTypeError(c,"invalid path");}
	error=script_import(e->owner,path);
	JS_FreeCString(c,path);
	if(error<0)return JS_ThrowInternalError(c,"%s",strerror(errno));
	return JS_UNDEFINED;
}

static void js_finalizer(JSRuntime*runtime,JSValue value){
	js_engine*e=JS_GetRuntimeOpaque(runtime);
	script_object_unref(JS_GetOpaque(value,e->resource));
}

/*
 * The native calls take functions as arguments only, so the ones that apps put
 * in an option map are moved there, for a direct sys.call as well.
 */
static const char js_framework_prelude[] =
	"(function(){"
	"const native=sys.call,wrap=Object.create(null);"
	"const fn=f=>typeof f==='function'?f:null;"
	"const overlay=x=>{x.close=()=>native('ui.overlay.close',x);return x;};"
	"wrap['ui.dialog']=(o,f)=>{const c=Object.assign({},o),checks=[];"
	"if(Array.isArray(c.fields))c.fields=c.fields.map((v,i)=>{const x=Object.assign({},v);"
	"if(typeof x.validate==='function'){checks[i]=x.validate;x.validate=true;}return x;});"
	"return overlay(native('ui.dialog',c,f,p=>checks[p.index](p.value,p.values)));};"
	"wrap['ui.sheet']=(o,f)=>overlay(native('ui.sheet',Object.assign({},o),f));"
	"wrap['ui.menu']=(i,f)=>overlay(native('ui.menu',i,f));"
	"wrap['ui.progress']=(o,f)=>{const x=overlay(native('ui.progress',Object.assign({},o),f));"
	"x.update=v=>native('ui.progress.update',x,v);return x;};"
	/* A template's rows come around again, so each keeps the handles of its widgets. */
	"const cells=id=>{const m=new Map();return{root:native('ui.vlist.cell',id,''),find:n=>{"
	"let x=m.get(n);if(!x)m.set(n,x=native('ui.vlist.cell',id,n));return x;}};};"
	"wrap['ui.vlist']=(h,o)=>{const c=Object.assign({},o),names=['bind','activate','select','scroll','resize','key'],"
	"f=names.map(k=>fn(c[k])),rows=new Map(),b=f[0],y=f[5];"
	"if(y)f[5]=p=>y(p.index);"
	"for(const k of names)if(typeof c[k]!=='string')delete c[k];"
	"if(b&&c.template!==undefined)f[0]=p=>{let r=rows.get(p.row);"
	"if(!r)rows.set(p.row,r=cells(p.row));return b(r,p.index);};"
	"const x=native('ui.vlist',h,c,...f);"
	"x.metrics=()=>native('ui.vlist.metrics',x);"
	"x.page=n=>native('ui.vlist.page',x,n);"
	"x.setColumns=v=>native('ui.vlist.setColumns',x,v);"
	"x.setFontSize=n=>native('ui.vlist.setFontSize',x,n);"
	"x.setRowHeight=n=>native('ui.vlist.setRowHeight',x,n);"
	"x.refresh=()=>native('ui.vlist.refresh',x);"
	"x.setCount=n=>native('ui.vlist.setCount',x,n);"
	"x.updateRow=i=>native('ui.vlist.updateRow',x,i);"
	"x.selection=()=>native('ui.vlist.selection',x);"
	"x.scrollTo=(i,...a)=>native('ui.vlist.scrollTo',x,i,...a);return x;};"
	"wrap['ui.on']=(n,...a)=>native(a.length>1?'ui.input':'ui.on',n,...a);"
	"wrap['ui.off']=(n,...a)=>a.length?native('ui.input',n,a[0],null):native('ui.off',n);"
	"sys.call=(n,...a)=>typeof n==='string'&&wrap[n]?wrap[n](...a):native(n,...a);"
	"globalThis.tr=s=>sys.call('tr',s);"
	"globalThis.ui={find:n=>sys.call('ui.find',n),on:wrap['ui.on'],off:wrap['ui.off'],"
	"close:()=>sys.call('ui.close'),focus:h=>sys.call('ui.focus',h),"
	"class:(h,...a)=>sys.call('ui.class',h,...a),"
	"placeholder:(h,...a)=>sys.call('ui.placeholder',h,...a),"
	"options:(h,o)=>sys.call('ui.options',h,Array.isArray(o)?o.join('\\n'):o),"
	"listen:(h,...a)=>sys.call('ui.listen',h,...a),theme:()=>sys.call('ui.theme'),"
	"bind_property:(s,a)=>sys.call('ui.bind_property',s,a),"
	"dialog:wrap['ui.dialog'],sheet:wrap['ui.sheet'],progress:wrap['ui.progress'],"
	"vlist:wrap['ui.vlist'],menu:wrap['ui.menu'],shortcut:(k,f)=>sys.call('ui.shortcut',k,f),"
	"keys:(h,...a)=>sys.call('ui.keys',h,...a),"
	"selection:(h,...a)=>sys.call('ui.selection',h,...(a.length?[{start:a[0],end:a.length>1?a[1]:a[0]}]:a)),"
	"image:(h,s)=>sys.call('ui.image',h,s),"
	"canvas:h=>sys.call('ui.canvas',h),a11y:(h,o)=>sys.call('ui.a11y',h,o),"
	"text:(h,...a)=>a.length?sys.call('ui.text',h,a[0]):sys.call('ui.text',h),"
	"value:(h,...a)=>a.length?sys.call('ui.value',h,a[0]):sys.call('ui.value',h),"
	"checked:(h,...a)=>a.length?sys.call('ui.checked',h,a[0]):sys.call('ui.checked',h),"
	"visible:(h,...a)=>a.length?sys.call('ui.visible',h,a[0]):sys.call('ui.visible',h),"
	"enabled:(h,...a)=>a.length?sys.call('ui.enabled',h,a[0]):sys.call('ui.enabled',h),create:(h,t,n)=>sys.call('ui.create',h,t,n),"
	"remove:h=>sys.call('ui.remove',h),clear:h=>sys.call('ui.clear',h),"
	"snackbar:(m,d)=>sys.call('ui.snackbar',m,d)};"
	"globalThis.nav={push:(v,p)=>sys.call('nav.push',v,p),pop:()=>sys.call('nav.pop'),"
	"replace:(v,p)=>sys.call('nav.replace',v,p),on:(e,f)=>sys.call('nav.on',e,f)};"
	"globalThis.app={args:()=>sys.call('app.args'),on:(e,f)=>sys.call('app.on',e,f),"
	"launch:(id,a)=>sys.call('app.launch',id,a),saveState:s=>{sys.call('state.save',s)},"
	"restoreState:()=>sys.call('state.restore'),clearState:()=>sys.call('state.clear')};"
	"})();";

static int js_init(script*s){
	js_engine*e=calloc(1,sizeof(*e));
	if(!e)return -1;
	s->engine=e;e->owner=s;
	const JSMallocFunctions allocator={qjs_calloc,qjs_malloc,qjs_free,qjs_realloc,js_usable};
	if(!(e->runtime=JS_NewRuntime2(&allocator,NULL)))return -1;
	JS_SetMemoryLimit(e->runtime,32*1024*1024);
	JS_SetMaxStackSize(e->runtime,512*1024);
	JS_SetRuntimeOpaque(e->runtime,e);
	JS_SetInterruptHandler(e->runtime,js_interrupt,e);
	if(!(e->context=JS_NewContext(e->runtime)))return -1;
	JS_SetContextOpaque(e->context,e);
	JS_SetHostPromiseRejectionTracker(e->runtime,js_rejected,e);
	JS_NewClassID(e->runtime,&e->resource);
	JSClassDef def={.class_name="Resource",.finalizer=js_finalizer};
	if(JS_NewClass(e->runtime,e->resource,&def)<0)return -1;
	JSValue global=JS_GetGlobalObject(e->context),sys=JS_NewObject(e->context),console=JS_NewObject(e->context);
	e->plain=JS_GetClassID(sys);
	JS_SetPropertyStr(e->context,sys,"call",JS_NewCFunction(e->context,js_call,"call",1));
	JS_SetPropertyStr(e->context,sys,"import",JS_NewCFunction(e->context,js_import,"import",1));
	JS_SetPropertyStr(e->context,sys,"null",JS_NULL);
	int rc=JS_SetPropertyStr(e->context,global,"sys",sys)<0? -1:0;
	if(JS_IsException(console)){ rc=-1;goto done; }
	if(!rc)rc=js_set_function(e->context,console,"log",js_print);
	if(!rc)rc=js_set_function(e->context,console,"info",js_print);
	if(!rc)rc=js_set_function(e->context,console,"warn",js_print);
	if(!rc)rc=js_set_function(e->context,console,"error",js_console_error);
	if(!rc)rc=JS_SetPropertyStr(e->context,global,"console",console)<0? -1:0;
	else JS_FreeValue(e->context,console);
	if(!rc)rc=js_set_function(e->context,global,"print",js_print);
	if(!rc){
		JSValue prelude=JS_Eval(e->context,js_framework_prelude,
			sizeof(js_framework_prelude)-1,"<framework>",JS_EVAL_TYPE_GLOBAL);
		if(JS_IsException(prelude))rc=-1;else JS_FreeValue(e->context,prelude);
	}
done:
	JS_FreeValue(e->context,global);
	return rc<0?-1:0;
}

static int js_eval(script*s,const char*src,size_t len,const char*name,bool repl){
	js_engine*e=s->engine;
	JSValue ret=JS_Eval(e->context,src,len,name,JS_EVAL_TYPE_GLOBAL);
	if(JS_IsException(ret)){ js_error(e->context);return -1; }
	if(repl&&!JS_IsUndefined(ret)){
		const char*p=JS_ToCString(e->context,ret);
		if(p)puts(p);
		JS_FreeCString(e->context,p);
	}
	JS_FreeValue(e->context,ret);
	return 0;
}

static int js_jobs(script*s){
	js_engine*e=s->engine;
	JSContext*c;
	int rc;
	while((rc=JS_ExecutePendingJob(e->runtime,&c))>0);
	if(rc<0)js_error(c);
	bool rejected=e->rejections!=NULL;
	while(e->rejections){
		js_rejection*r=e->rejections;e->rejections=r->next;
		JS_Throw(e->context,JS_DupValue(e->context,r->reason));js_error(e->context);
		JS_FreeValue(e->context,r->promise);JS_FreeValue(e->context,r->reason);free(r);
	}
	return rc<0||rejected||s->failed?-1:0;
}

static void js_destroy(script*s){
	js_engine*e=s->engine;
	if(!e)return;
	if(e->runtime)JS_SetHostPromiseRejectionTracker(e->runtime,NULL,NULL);
	while(e->rejections){
		js_rejection*r=e->rejections;e->rejections=r->next;
		JS_FreeValueRT(e->runtime,r->promise);JS_FreeValueRT(e->runtime,r->reason);free(r);
	}
	if(e->context)JS_FreeContext(e->context);
	if(e->runtime)JS_FreeRuntime(e->runtime);
	free(e);s->engine=NULL;
}

const script_engine script_js={"js",js_init,js_eval,js_jobs,js_destroy};
static const char*const js_aliases[]={"js","javascript","quickjs"};
static const script_backend js_backend={
	.name="js",.aliases=js_aliases,.alias_count=sizeof(js_aliases)/sizeof(*js_aliases),
	.capabilities=SCRIPT_BACKEND_JOBS|SCRIPT_BACKEND_SANDBOXED,.engine=&script_js,
	.apis=NULL,.api_count=0,
};
REGISTER_SCRIPT_BACKEND(js,js_backend);
