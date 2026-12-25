/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus"
#include"ipcbus-private.h"
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/mm/memory.h>

typedef struct listing_page{
	ipcbus_writer out,row;
	ipcbus_entry*entries[IPCBUS_LIST_PAGE_MAX];
	uint64_t data[2][IPCBUS_LIST_PAGE_BYTES/8];
}listing_page;

#ifdef CONFIG_FULL_SELFTEST
static mutex list_page_test_lock;
static pid_t list_page_test_tgid;
static char list_page_test_prefix[IPCBUS_PATH_MAX];

static int list_page_test_fail_next(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*prefix=ipcbus_view_string(ipcbus_view_get(request,"prefix"),NULL);
	pid_t tgid=0;
	(void)priv;
	if(!prefix||ipcbus_check_path(prefix))return -EINVAL;
	ipcbus_kcall_sender(call,NULL,&tgid,NULL);
	if(!tgid)return -EPERM;
	mutex_lock_uninterruptible(&list_page_test_lock);
	strlcpy(list_page_test_prefix,prefix,sizeof(list_page_test_prefix));
	list_page_test_tgid=tgid;
	mutex_unlock(&list_page_test_lock);
	return 0;
}
#endif

static int list_page(ipcbus_kcall*call,void*priv){
	ipcbus_view req=ipcbus_kcall_request(call),cursor=ipcbus_view_get(req,"cursor");
	const char*prefix="/",*path=NULL,*name=NULL;
	int64_t kind=0;
	(void)priv;
	if(req.at&&!ipcbus_view_is_null(req)){
		if(ipcbus_view_type(req)!=IPCBUS_TYPE_MAP)return -EINVAL;
		ipcbus_view value=ipcbus_view_get(req,"prefix");
		if(value.at&&!(prefix=ipcbus_view_string(value,NULL)))return -EINVAL;
	}
	if(ipcbus_check_path(prefix))return -EINVAL;
#ifdef CONFIG_FULL_SELFTEST
	{
		pid_t tgid=0;
		bool fail=false;
		ipcbus_kcall_sender(call,NULL,&tgid,NULL);
		mutex_lock_uninterruptible(&list_page_test_lock);
		if(tgid&&tgid==list_page_test_tgid&&
		   !strcmp(prefix,list_page_test_prefix)){
			list_page_test_tgid=0;
			list_page_test_prefix[0]=0;
			fail=true;
		}
		mutex_unlock(&list_page_test_lock);
		if(fail)return -EIO;
	}
#endif
	if(cursor.at&&!ipcbus_view_is_null(cursor)){
		if(ipcbus_view_type(cursor)!=IPCBUS_TYPE_MAP)return -EINVAL;
		path=ipcbus_view_string(ipcbus_view_get(cursor,"path"),NULL);
		name=ipcbus_view_string(ipcbus_view_get(cursor,"name"),NULL);
		if(!path||!name||ipcbus_check_names(path,name)||
		   !ipcbus_view_int(ipcbus_view_get(cursor,"kind"),&kind)||
		   (kind!=IPCBUS_KIND_CHANNEL&&kind!=IPCBUS_KIND_METHOD&&kind!=IPCBUS_KIND_PROPERTY))return -EINVAL;
		size_t plen=strlen(prefix);
		if(plen>1&&(strncmp(path,prefix,plen)||(path[plen]&&path[plen]!='/')))return -EINVAL;
	}
	int r=0;
	listing_page*page=kvzalloc(sizeof(*page));
	if(!page)return -ENOMEM;
	ipcbus_writer_init(&page->out,page->data[0],sizeof(page->data[0]));
	ipcbus_writer_init(&page->row,page->data[1],sizeof(page->data[1]));
	bool more=false;
	size_t n=0;
	ipcbus_entry*last=NULL;
	ipcbus_kread read;
	unsigned count=0;
	ipcbus_kcall_read(call,&read);
	ipcbus_write_map_begin(&page->out);
	ipcbus_write_key(&page->out,"unavailable");ipcbus_write_array_begin(&page->out);
	if(!path&&(r=ipcbus_namespace_list(prefix,&page->out)))goto done;
	ipcbus_write_array_end(&page->out);
	n=ipcbus_entry_page_visible(prefix,path,name,(uint8_t)kind,page->entries,IPCBUS_LIST_PAGE_MAX,&more,&read,call->cred);
	ipcbus_write_key(&page->out,"entries");ipcbus_write_array_begin(&page->out);
	for(size_t i=0;i<n;i++){
		ipcbus_entry*entry=page->entries[i];
		ipcbus_writer_reset(&page->row);
		if(!ipcbus_listed_write(&page->row,entry,call,2)){last=entry;continue;}
		const void*data;
		size_t len;
		if((r=ipcbus_writer_finish(&page->row,&data,&len)))goto done;
		/* Reserve the array index and the continuation map before appending. */
		if(page->out.len+len+1024+8*(count+1)>IPCBUS_LIST_PAGE_BYTES){
			if(!count){r=EMSGSIZE;goto done;}
			more=true;
			break;
		}
		if((r=ipcbus_write_view(&page->out,ipcbus_view_root(data,len,NULL))))goto done;
		last=entry;
		count++;
	}
	ipcbus_write_array_end(&page->out);
	ipcbus_write_key(&page->out,"next");
	if(more&&last){
		ipcbus_write_map_begin(&page->out);
		ipcbus_write_key(&page->out,"path");ipcbus_write_string(&page->out,last->key);
		ipcbus_write_key(&page->out,"name");ipcbus_write_string(&page->out,last->name);
		ipcbus_write_key(&page->out,"kind");ipcbus_write_int(&page->out,last->kind);
		ipcbus_write_map_end(&page->out);
	}else ipcbus_write_null(&page->out);
	ipcbus_write_map_end(&page->out);
	const void*data;
	size_t len;
	if(!(r=ipcbus_writer_finish(&page->out,&data,&len)))r=ipcbus_kcall_reply(call,data,len);
done:
	for(size_t i=0;i<n;i++)ipcbus_entry_put(page->entries[i]);
	ipcbus_writer_fini(&page->row);
	ipcbus_writer_fini(&page->out);
	kvfree(page);
	return r?-r:(int)count;
}

static void listing_init(void){
	ipcbus_kmethod*method;
	#ifdef CONFIG_FULL_SELFTEST
	mutex_init(&list_page_test_lock,"ipcbus-list-page-test");
	#endif
	int r=ipcbus_kmethod_create_group("/bus","ListPage",0,0,0555,list_page,NULL,&method);
	if(r)log_error("register ListPage failed: %s",strerror(r));
#ifdef CONFIG_FULL_SELFTEST
		r=ipcbus_kmethod_create_group("/kernel/tests/ipcbus",
			"FailNextListPage",0,0,0600,list_page_test_fail_next,NULL,&method);
	if(r)log_error("register ListPage test fault failed: %s",strerror(r));
#endif
}
REGISTER_TASK_INIT(listing_init);
