/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"script.h"
#include<lua.h>
#include<lauxlib.h>
#include<lualib.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

typedef struct lua_callback{
	script_callback base;
	lua_State*state;
	int reference;
}lua_callback;

static char null_value;

static int lua_error_message(lua_State*l){
	if(lua_istable(l,1)){ lua_pushliteral(l,"message");lua_rawget(l,1); }
	else lua_pushvalue(l,1);
	return 1;
}

static void lua_error_print(lua_State*l){
	int top=lua_gettop(l);
	const char*message="Lua exception";
	if(lua_checkstack(l,3)){
		lua_pushcfunction(l,lua_error_message);lua_pushvalue(l,top);
		if(!lua_pcall(l,1,1,0)&&lua_type(l,-1)==LUA_TSTRING)message=lua_tostring(l,-1);
	}
	fprintf(stderr,"script: %s\n",message);
	lua_settop(l,top);
}

#ifdef SCRIPT_TEST
static void*lua_test_alloc(void*data,void*ptr,size_t old,size_t size){
	script*s=data;
	if(!size){ free(ptr);return NULL; }
	(void)old;
	return script_test_fail_alloc(s)?NULL:realloc(ptr,size);
}
#endif

static ipcbus_value*lua_read(lua_State*l,int at,unsigned depth){
	ipcbus_value*v=NULL;
	if(depth>SCRIPT_DEPTH||!lua_checkstack(l,4))return NULL;
	at=lua_absindex(l,at);
	switch(lua_type(l,at)){
		case LUA_TNIL:return ipcbus_value_null();
		case LUA_TBOOLEAN:return ipcbus_value_bool(lua_toboolean(l,at));
		case LUA_TNUMBER:return lua_isinteger(l,at)?ipcbus_value_int(lua_tointeger(l,at)):
			ipcbus_value_number(lua_tonumber(l,at));
		case LUA_TSTRING:{
			size_t n;
			const char*p=lua_tolstring(l,at,&n);
			ipcbus_value*value=ipcbus_value_stringn(p,n);
			return value?value:ipcbus_value_blob(p,n);
		}
		case LUA_TLIGHTUSERDATA:
			return lua_touserdata(l,at)==&null_value?ipcbus_value_null():NULL;
		case LUA_TUSERDATA:{
			script_object**o=luaL_testudata(l,at,"script.resource");
			if(o)return *o?script_object_value(*o):NULL;
			ipcbus_value**blob=luaL_testudata(l,at,"script.buffer");
			size_t n;
			const void*p=blob?ipcbus_value_as_blob(*blob,&n):NULL;
			return p?ipcbus_value_blob(p,n):NULL;
		}
		case LUA_TTABLE:{
			size_t count=0,n=lua_rawlen(l,at);
			bool array=n>0;
			if(lua_getmetatable(l,at)){
				luaL_getmetatable(l,"script.array");
				array=lua_rawequal(l,-1,-2);
				lua_pop(l,2);
			}
			lua_pushnil(l);
			while(lua_next(l,at)){
				count++;
				if(array&&(!lua_isinteger(l,-2)||lua_tointeger(l,-2)<1||lua_tointeger(l,-2)>n)){
					lua_pop(l,2);return NULL;
				}
				lua_pop(l,1);
			}
			if(array&&count!=n)return NULL;
			if(!(v=array?ipcbus_value_array():ipcbus_value_map()))return NULL;
			if(array){
				for(size_t i=1;i<=n;i++){
					lua_rawgeti(l,at,i);
					ipcbus_value*item=lua_read(l,-1,depth+1);
					lua_pop(l,1);
					if(!item||script_tree_append(v,item)<0)goto fail;
				}
			}else{
				lua_pushnil(l);
				while(lua_next(l,at)){
					size_t len=0;
					const char*key=lua_type(l,-2)==LUA_TSTRING?lua_tolstring(l,-2,&len):NULL;
					ipcbus_value*item=key&&strlen(key)==len?lua_read(l,-1,depth+1):NULL;
					int rc=item?script_tree_set(v,key,item):-1;
					lua_pop(l,1);
					if(rc<0){ lua_pop(l,1);goto fail; }
				}
			}
			return v;
		}
		default:return NULL;
	}
fail:
	script_tree_free(v);
	return NULL;
}

static void lua_write(lua_State*l,const ipcbus_value*v){
	if(!lua_checkstack(l,4))luaL_error(l,"out of memory");
	bool b;
	int64_t n;
	double d;
	size_t len;
	const void*p;
	switch(ipcbus_value_type(v)){
		case IPCBUS_TYPE_NULL:lua_pushlightuserdata(l,&null_value);break;
		case IPCBUS_TYPE_BOOL:ipcbus_value_as_bool(v,&b);lua_pushboolean(l,b);break;
		case IPCBUS_TYPE_INTEGER:ipcbus_value_as_int(v,&n);lua_pushinteger(l,n);break;
		case IPCBUS_TYPE_NUMBER:ipcbus_value_as_number(v,&d);lua_pushnumber(l,d);break;
		case IPCBUS_TYPE_STRING:p=ipcbus_value_as_string(v,&len);lua_pushlstring(l,p,len);break;
		case IPCBUS_TYPE_BLOB:{
			ipcbus_value**blob=lua_newuserdatauv(l,sizeof(*blob),0);
			*blob=NULL;
			luaL_setmetatable(l,"script.buffer");
			p=ipcbus_value_as_blob(v,&len);
			if(!(*blob=ipcbus_value_blob(p,len)))luaL_error(l,"out of memory");
			break;
		}
		case IPCBUS_TYPE_FD:case IPCBUS_TYPE_SHM:{
			script_object**o=lua_newuserdatauv(l,sizeof(*o),0);
			*o=NULL;luaL_setmetatable(l,"script.resource");
			if(!(*o=script_object_import(*(script**)lua_getextraspace(l),v)))luaL_error(l,"%s",strerror(errno));
			break;
		}
		case IPCBUS_TYPE_ARRAY:case IPCBUS_TYPE_MAP:{
			bool array=ipcbus_value_type(v)==IPCBUS_TYPE_ARRAY;
			lua_newtable(l);
			if(array)luaL_setmetatable(l,"script.array");
			for(size_t i=0;i<ipcbus_value_count(v);i++){
				lua_write(l,script_tree_at(v,i));
				if(array)lua_rawseti(l,-2,i+1);
				else lua_setfield(l,-2,ipcbus_value_key_at(v,i));
			}
			break;
		}
		default:luaL_error(l,"unsupported native value");
	}
}

static int lua_push_value(lua_State*l){
	lua_write(l,lua_touserdata(l,1));
	return 1;
}

static void lua_interrupt(lua_State*l,lua_Debug*debug){
	(void)debug;
	if(!script_overdue(*(script**)lua_getextraspace(l)))return;
	/* A pcall in the script catches this, so what comes after it fails as well. */
	lua_sethook(l,lua_interrupt,LUA_MASKCOUNT,1);
	luaL_error(l,"timed out");
}

static int lua_invoke_result(script_callback*base,const ipcbus_value*v,ipcbus_value**out){
	lua_callback*cb=(lua_callback*)base;
	lua_State*l=cb->state;
	const bool timed=(*(script**)lua_getextraspace(l))->deadline&&!lua_gethook(l);
	lua_rawgeti(l,LUA_REGISTRYINDEX,cb->reference);
	lua_pushcfunction(l,lua_push_value);lua_pushlightuserdata(l,(void*)v);
	int rc=lua_pcall(l,1,1,0);
	if(timed)lua_sethook(l,lua_interrupt,LUA_MASKCOUNT,1000);
	if(!rc)rc=lua_pcall(l,1,out?1:0,0);
	else lua_remove(l,-2);
	if(timed)lua_sethook(l,NULL,0,0);
	if(rc){ lua_error_print(l);lua_pop(l,1); }
	else if(out){
		*out=lua_read(l,-1,0);lua_pop(l,1);
		if(!*out){ errno=EINVAL;return -1; }
	}
	return rc?-1:0;
}

static int lua_invoke(script_callback*base,const ipcbus_value*v){
	return lua_invoke_result(base,v,NULL);
}

static void lua_release(script_callback*base){
	lua_callback*cb=(lua_callback*)base;
	luaL_unref(cb->state,LUA_REGISTRYINDEX,cb->reference);free(cb);
}

static int lua_output(lua_State*l,FILE*out){
	int n=lua_gettop(l),error=0;
	script_value args[SCRIPT_ARGS]={0};
	if(n>SCRIPT_ARGS)return luaL_error(l,"too many print arguments");
	for(int i=1;i<=n;i++){
		if(!(args[i-1].value=lua_read(l,i,0))){ error=EINVAL;goto done; }
	}
	if(script_print(args,n,out)<0)error=errno?errno:EIO;
done:
	for(int i=0;i<SCRIPT_ARGS;i++)script_value_free(args+i);
	if(error)return luaL_error(l,"%s",strerror(error));
	return 0;
}

static int lua_print(lua_State*l){ return lua_output(l,stdout); }

typedef struct lua_call_frame{
	script_value args[SCRIPT_ARGS],out;
}lua_call_frame;

static int lua_native_call_inner(lua_State*l){
	script*s=*(script**)lua_getextraspace(l);
	lua_call_frame*frame=lua_touserdata(l,lua_upvalueindex(1));
	script_value*args=frame->args,*out=&frame->out;
	int n=lua_gettop(l),error=0;
	size_t len;
	const char*name=luaL_checklstring(l,1,&len);
	if(n<1||n>SCRIPT_ARGS+1||strlen(name)!=len)return luaL_error(l,"call(name, arguments...)");
	for(int i=2;i<=n;i++){
		script_value*a=args+i-2;
		script_object**o=luaL_testudata(l,i,"script.resource");
		if(o){ a->object=*o;script_object_ref(*o);if(*o)a->value=script_object_value(*o); }
		else if(lua_isfunction(l,i)){
			lua_callback*cb=calloc(1,sizeof(*cb));
			if(!cb){ error=ENOMEM;goto done; }
			cb->base=(script_callback){.refs=1,.invoke=lua_invoke,
				.invoke_result=lua_invoke_result,.release=lua_release};
			cb->state=s->engine;cb->reference=LUA_NOREF;a->callback=&cb->base;
			lua_pushvalue(l,i);cb->reference=luaL_ref(l,LUA_REGISTRYINDEX);
		}else if(!(a->value=lua_read(l,i,0))){ error=EINVAL;goto done; }
	}
	if(script_call(s,name,n-1,args,out)<0){ error=errno;goto done; }
	if(out->object){
#ifdef SCRIPT_TEST
		if(script_test_wrap(s))script_test_set_fail_alloc(s,true);
#endif
		script_object**o=lua_newuserdatauv(l,sizeof(*o),0);
		*o=NULL;luaL_setmetatable(l,"script.resource");
		*o=out->object;out->object=NULL;
	}else lua_write(l,out->value);
done:
	if(error){
		lua_newtable(l);
		lua_pushinteger(l,error);lua_setfield(l,-2,"errno");
		lua_pushstring(l,script_error_text(s,error));lua_setfield(l,-2,"message");
		return lua_error(l);
	}
	return 1;
}

static int lua_native_call(lua_State*l){
	lua_call_frame frame={0};
	int n=lua_gettop(l);
	if(!lua_checkstack(l,3))return luaL_error(l,"out of memory");
	lua_pushlightuserdata(l,&frame);lua_pushcclosure(l,lua_native_call_inner,1);
	lua_insert(l,1);
	int rc=lua_pcall(l,n,1,0);
#ifdef SCRIPT_TEST
	script_test_set_fail_alloc(*(script**)lua_getextraspace(l),false);
#endif
	for(int i=0;i<SCRIPT_ARGS;i++)script_value_free(frame.args+i);
	script_result_discard(&frame.out);
	if(rc)return lua_error(l);
	return 1;
}

static int lua_import(lua_State*l){
	script*s=*(script**)lua_getextraspace(l);
	size_t length;
	const char*path=luaL_checklstring(l,1,&length);
	if(strlen(path)!=length||script_import(s,path)<0)
		return luaL_error(l,"import failed: %s",strerror(errno));
	return 0;
}

/* Moves option functions to arguments as the JS one does; returns the handle methods. */
static const char lua_framework_prelude[] =
	"local native,wrap=sys.call,{}\n"
	"local function copy(o) local c={} for k,v in pairs(o or {}) do c[k]=v end return c end\n"
	"local function take(c,k) local f=c[k] if type(f)~='function' then return nil end c[k]=nil return f end\n"
	"wrap['ui.dialog']=function(o,f) local c,checks=copy(o),{} "
	"if c.fields then local list={} for i,v in ipairs(c.fields) do local x=copy(v) "
	"checks[i]=take(x,'validate') if checks[i] then x.validate=true end list[i]=x end c.fields=list end "
	"return native('ui.dialog',c,f,function(p) return checks[p.index+1](p.value,p.values) end) end\n"
	"wrap['ui.vlist']=function(h,o) local c=copy(o) "
	"local b,a,s,m,r=take(c,'bind'),take(c,'activate'),take(c,'select'),take(c,'scroll'),take(c,'resize') "
	"local y,k=take(c,'key') if y then k=function(p) return y(p.index) end end "
	"if b and c.template then local bind,rows=b,{} b=function(p) local row=rows[p.row] "
	"if not row then local id,known=p.row,{} row={root=native('ui.vlist.cell',id,'')} "
	"row.find=function(n) local x=known[n] if not x then x=native('ui.vlist.cell',id,n) known[n]=x end return x end "
	"rows[id]=row end return bind(row,p.index) end end "
	"return native('ui.vlist',h,c,b,a,s,m,r,k) end\n"
	"wrap['ui.on']=function(n,e,...) if select('#',...)>0 then return native('ui.input',n,e,...) end "
	"return native('ui.on',n,e) end\n"
	"wrap['ui.off']=function(n,e) if e then return native('ui.input',n,e,nil) end return native('ui.off',n) end\n"
	"sys.call=function(n,...) local w=wrap[n] if w then return w(...) end return native(n,...) end\n"
	"function tr(s) return sys.call('tr',s) end\n"
	"ui={} ui.find=function(n) return sys.call('ui.find',n) end "
	"ui.on=wrap['ui.on'] ui.off=wrap['ui.off'] "
	"ui.close=function() return sys.call('ui.close') end "
	"ui.focus=function(h) return sys.call('ui.focus',h) end "
	"ui.class=function(h,...) return sys.call('ui.class',h,...) end "
	"ui.placeholder=function(h,...) return sys.call('ui.placeholder',h,...) end "
	"ui.options=function(h,o) if type(o)=='table' then o=table.concat(o,'\\n') end return sys.call('ui.options',h,o) end "
	"ui.listen=function(h,...) return sys.call('ui.listen',h,...) end "
	"ui.theme=function() return sys.call('ui.theme') end "
	"ui.bind_property=function(s,a) return sys.call('ui.bind_property',s,a) end "
	"ui.dialog=wrap['ui.dialog'] ui.vlist=wrap['ui.vlist'] "
	"ui.sheet=function(o,f) return sys.call('ui.sheet',copy(o),f) end "
	"ui.progress=function(o,f) return sys.call('ui.progress',copy(o),f) end "
	"ui.menu=function(i,f) return sys.call('ui.menu',i,f) end "
	"ui.shortcut=function(k,f) return sys.call('ui.shortcut',k,f) end "
	"ui.keys=function(h,f,o) if o then return sys.call('ui.keys',h,f,o) end return sys.call('ui.keys',h,f) end "
	"ui.selection=function(h,s,e) if s then return sys.call('ui.selection',h,{start=s,['end']=e or s}) end "
	"return sys.call('ui.selection',h) end "
	"ui.image=function(h,s) return sys.call('ui.image',h,s) end "
	"ui.canvas=function(h) return sys.call('ui.canvas',h) end "
	"ui.a11y=function(h,o) return sys.call('ui.a11y',h,o) end "
	"ui.text=function(h,v) if v==nil then return sys.call('ui.text',h) else return sys.call('ui.text',h,v) end end "
	"ui.value=function(h,v) if v==nil then return sys.call('ui.value',h) else return sys.call('ui.value',h,v) end end "
	"ui.checked=function(h,v) if v==nil then return sys.call('ui.checked',h) else return sys.call('ui.checked',h,v) end end "
	"ui.visible=function(h,v) if v==nil then return sys.call('ui.visible',h) else return sys.call('ui.visible',h,v) end end "
	"ui.enabled=function(h,v) if v==nil then return sys.call('ui.enabled',h) else return sys.call('ui.enabled',h,v) end end "
	"ui.create=function(h,t,n) return sys.call('ui.create',h,t,n) end "
	"ui.remove=function(h) return sys.call('ui.remove',h) end ui.clear=function(h) return sys.call('ui.clear',h) end "
	"ui.snackbar=function(m,d) return sys.call('ui.snackbar',m,d) end\n"
	"nav={push=function(v,p) return sys.call('nav.push',v,p) end,pop=function() return sys.call('nav.pop') end,"
	"replace=function(v,p) return sys.call('nav.replace',v,p) end,on=function(e,f) return sys.call('nav.on',e,f) end}\n"
	"app={args=function() return sys.call('app.args') end,on=function(e,f) return sys.call('app.on',e,f) end,"
	"launch=function(id,a) return sys.call('app.launch',id,a) end,"
	"saveState=function(s) sys.call('state.save',s) end,restoreState=function() return sys.call('state.restore') end,"
	"clearState=function() return sys.call('state.clear') end}\n"
	"return {refresh=function(x) return native('ui.vlist.refresh',x) end,"
	"setCount=function(x,n) return native('ui.vlist.setCount',x,n) end,"
	"updateRow=function(x,i) return native('ui.vlist.updateRow',x,i) end,"
	"selection=function(x) return native('ui.vlist.selection',x) end,"
	"scrollTo=function(x,i,n) if n==nil then return native('ui.vlist.scrollTo',x,i) end "
	"return native('ui.vlist.scrollTo',x,i,n) end,"
	"metrics=function(x) return native('ui.vlist.metrics',x) end,"
	"page=function(x,n) return native('ui.vlist.page',x,n) end,"
	"setColumns=function(x,v) return native('ui.vlist.setColumns',x,v) end,"
	"setFontSize=function(x,n) return native('ui.vlist.setFontSize',x,n) end,"
	"setRowHeight=function(x,n) return native('ui.vlist.setRowHeight',x,n) end,"
	"update=function(x,v) return native('ui.progress.update',x,v) end,"
	"close=function(x) return native('ui.overlay.close',x) end}\n";

static int lua_resource_gc(lua_State*l){
	script_object**o=luaL_checkudata(l,1,"script.resource");
	script_object_unref(*o);*o=NULL;
	return 0;
}
static int lua_buffer_gc(lua_State*l){
	ipcbus_value**v=luaL_checkudata(l,1,"script.buffer");
	ipcbus_value_free(*v);*v=NULL;
	return 0;
}

static int lua_init(script*s){
#ifdef SCRIPT_TEST
	lua_State*l=lua_newstate(lua_test_alloc,s);
#else
	lua_State*l=luaL_newstate();
#endif
	if(!l)return -1;
	s->engine=l;*(script**)lua_getextraspace(l)=s;
	const struct{ const char*name;lua_CFunction open; }libs[]={
		{"_G",luaopen_base},{"table",luaopen_table},{"string",luaopen_string},
		{"utf8",luaopen_utf8},{"coroutine",luaopen_coroutine},
	};
	for(size_t i=0;i<sizeof(libs)/sizeof(*libs);i++){ luaL_requiref(l,libs[i].name,libs[i].open,1);lua_pop(l,1); }
	if(s->restricted){
		lua_pushnil(l);lua_setglobal(l,"dofile");
		lua_pushnil(l);lua_setglobal(l,"loadfile");
	}
	luaL_newmetatable(l,"script.resource");
	lua_pushcfunction(l,lua_resource_gc);lua_setfield(l,-2,"__gc");lua_pop(l,1);
	luaL_newmetatable(l,"script.buffer");
	lua_pushcfunction(l,lua_buffer_gc);lua_setfield(l,-2,"__gc");lua_pop(l,1);
	luaL_newmetatable(l,"script.array");lua_pop(l,1);
	lua_newtable(l);
	lua_pushcfunction(l,lua_native_call);lua_setfield(l,-2,"call");
	lua_pushcfunction(l,lua_import);lua_setfield(l,-2,"import");
	lua_pushlightuserdata(l,&null_value);lua_setfield(l,-2,"null");
	lua_setglobal(l,"sys");
	lua_pushcfunction(l,lua_print);lua_setglobal(l,"print");
	if(luaL_loadbufferx(l,lua_framework_prelude,sizeof(lua_framework_prelude)-1,
		"<framework>","t")||lua_pcall(l,0,1,0)){
		lua_error_print(l);lua_pop(l,1);return -1;
	}
	luaL_getmetatable(l,"script.resource");
	lua_insert(l,-2);lua_setfield(l,-2,"__index");lua_pop(l,1);
	return 0;
}

static int lua_eval(script*s,const char*src,size_t len,const char*name,bool repl){
	lua_State*l=s->engine;
	int rc=luaL_loadbufferx(l,src,len,name,"t");
	(void)repl;
	if(!rc)rc=lua_pcall(l,0,0,0);
	if(rc){ lua_error_print(l);lua_pop(l,1); }
	return rc?-1:0;
}
static void lua_destroy(script*s){ if(s->engine)lua_close(s->engine);s->engine=NULL; }
const script_engine script_lua={"lua",lua_init,lua_eval,NULL,lua_destroy};
static const char*const lua_aliases[]={"lua"};
static const script_backend lua_backend={
	.name="lua",.aliases=lua_aliases,.alias_count=sizeof(lua_aliases)/sizeof(*lua_aliases),
	.capabilities=SCRIPT_BACKEND_SANDBOXED,.engine=&script_lua,
	.apis=NULL,.api_count=0,
};
REGISTER_SCRIPT_BACKEND(lua,lua_backend);
