/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_MODULE_H
#define _KERNEL_MODULE_H
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<defines.h>
#include<kernel/core/initdata.h>

typedef struct module module;
typedef struct module_symbol{
	const char*name;
	const void*address;
	bool gpl;
}module_symbol;
typedef struct module_parameter{
	const char*name;
	void*value;
	unsigned type;
}module_parameter;

#define MODULE_PARAM_int 1
#define MODULE_PARAM_uint 2
#define MODULE_PARAM_bool 3
#define MODULE_PARAM_charp 4
#define MODULE_JOIN1(a,b) a##b
#define MODULE_JOIN(a,b) MODULE_JOIN1(a,b)
#ifdef MODULE
extern module*__this_module;
#define THIS_MODULE (__this_module)
#define MODULE_INFO(tag,text) static const char MODULE_JOIN(__modinfo_,__COUNTER__)[] \
	__attribute__((used,section(".modinfo")))=#tag "=" text
#define MODULE_LICENSE(text) MODULE_INFO(license,text)
#define MODULE_ALIAS(text) MODULE_INFO(alias,text)
#define MODULE_DEPENDS(text) MODULE_INFO(depends,text)
#define MODULE_DEVICE_TABLE(bus,table) extern __typeof__(table) __mod_##bus##__##table##_device_table \
	__attribute__((alias(#table)))
#define module_init(fn) int init_module(void){return fn();}
#define module_exit(fn) int cleanup_module(void){return fn();}
#define module_param(name,kind,perm) static const module_parameter __param_##name \
	__attribute__((used,aligned(8),section(".module.params")))={#name,&name,MODULE_PARAM_##kind}
#define __MODULE_EXPORT(sym,restricted) static const module_symbol __export_##sym \
	__attribute__((used,aligned(8),section(".module.exports")))={#sym,&sym,restricted}
#elif defined(CONFIG_MODULES)
#define THIS_MODULE NULL
#define __MODULE_EXPORT(sym,restricted) \
	static const module_symbol __export_##sym={#sym,&sym,restricted}; \
	INITDATA(export_##sym,INITDATA_MODULE_EXPORT,&__export_##sym)
#else
#define THIS_MODULE NULL
#define __MODULE_EXPORT(sym,restricted)
#endif
#define EXPORT_SYMBOL(sym) __MODULE_EXPORT(sym,false)
#define EXPORT_SYMBOL_GPL(sym) __MODULE_EXPORT(sym,true)

#ifdef CONFIG_MODULES
extern bool module_get(module*owner);
extern void module_put(module*owner);
extern int module_load(const char*name,const void*image,size_t size,const char*args);
extern int module_load_file(const char*path,const char*args);
extern int module_unload(const char*name);
extern int module_request(const char*name);
extern int module_request_args(const char*name,const char*args);
extern int module_request_alias(const char*alias);
extern int module_request_alias_args(const char*alias,const char*args);
extern void module_alias_notify(const char*alias);
#else
static inline bool module_get(module*owner){(void)owner;return true;}
static inline void module_put(module*owner){(void)owner;}
static inline void module_alias_notify(const char*alias){(void)alias;}
#endif
#endif
