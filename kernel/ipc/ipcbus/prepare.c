/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"ipcbus-private.h"
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>

static ipcbus_namespace*namespaces;

static bool under(const char*path,const char*prefix){
	size_t n=strlen(prefix);
	return n==1?!strcmp(prefix,"/"):!strncmp(path,prefix,n)&&(!path[n]||path[n]=='/');
}

/* Whether prefix is a proper ancestor of path, as "/kernel" is of it. */
static bool ancestor(const char*prefix,const char*path){
	return strcmp(prefix,path)&&under(path,prefix);
}

static int prepare(const char*prefix,ipcbus_writer*w){
	if(!prefix)return 0;
	for(ipcbus_namespace*p=__atomic_load_n(&namespaces,__ATOMIC_ACQUIRE);p;p=p->next)
		if(under(prefix,p->prefix)||under(p->prefix,prefix)){
			int r=p->prepare();
			int old=__atomic_exchange_n(&p->last_error,r,__ATOMIC_ACQ_REL);
			if(!r)continue;
			if(r==EINTR)return r;
			/* An optional service that a wider preparation ran into
			 * is simply absent when the platform lacks the feature,
			 * so it must not fail or annotate the parent prefix.
			 * Asking for it by name gets the error, but no warning.
			 * Real failures of an optional service still surface. */
			bool missing=p->optional&&(r==ENOTSUP||r==ENODEV);
			bool absent=missing&&ancestor(prefix,p->prefix);
			ipcbus_writer detail;
			const void*data;
			size_t len;
			ipcbus_writer_init(&detail,NULL,0);
			ipcbus_write_map_begin(&detail);
			ipcbus_write_key(&detail,"service");ipcbus_write_string(&detail,p->prefix);
			ipcbus_write_key(&detail,"error");ipcbus_write_int(&detail,r);
			if(p->status)p->status(&detail);
			ipcbus_write_map_end(&detail);
			if(!ipcbus_writer_finish(&detail,&data,&len)){
				ipcbus_view v=ipcbus_view_root(data,len,NULL);
				const char*path=ipcbus_view_string(ipcbus_view_get(v,"path"),NULL);
				const char*name=ipcbus_view_string(ipcbus_view_get(v,"name"),NULL);
				const char*stage=ipcbus_view_string(ipcbus_view_get(v,"stage"),NULL);
				if(old!=r&&!missing)log_warning("unavailable service=%s path=%s "
					"name=%s stage=%s prefix=%s error=%d",p->prefix,
					path?:p->prefix,name?:"prepare",stage?:"prepare",prefix,r);
				if(w&&!absent)ipcbus_write_view(w,v);
			}
			ipcbus_writer_fini(&detail);
			if(absent)continue;
			if(!w)return r;
		}
	return 0;
}

int ipcbus_namespace_prepare(const char*prefix){return prepare(prefix,NULL);}
int ipcbus_namespace_list(const char*prefix,ipcbus_writer*w){return prepare(prefix,w);}

static void namespaces_init(void){
	FOREACH_INITDATA(INITDATA_IPCBUS_NAMESPACE,item){
		ipcbus_namespace*p=item.data->value;
		p->next=namespaces;
		__atomic_store_n(&namespaces,p,__ATOMIC_RELEASE);
	}
}
REGISTER_TASK_INIT(namespaces_init);
