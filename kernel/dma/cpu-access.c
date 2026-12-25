/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdlib.h>
#include<kernel/dma/buffer.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/vma.h>
#include<kernel/task/sync.h>

typedef struct cpu_access{
	struct cpu_access*next;
	dma_buf*buf;
	struct mm_struct*mm;
	uint64_t bus;
	ipcbus_kwatch*watch;
}cpu_access;

static mutex access_lock=mutex_initiator("dma-buf-cpu-access");
static cpu_access*accesses;
static ipcbus_kmethod*begin_method,*end_method;
static mutex prepare_lock=mutex_initiator("dma-cpu-prepare");

static void owner_gone(uint64_t bus,void*priv){
	cpu_access*a=priv;
	(void)bus;
	mutex_lock_uninterruptible(&access_lock);
	cpu_access**link=&accesses;
	while(*link&&*link!=a)link=&(*link)->next;
	bool removed=*link!=NULL;
	if(removed){
		*link=a->next;
		dma_buf_cpu_owner_dead(a->buf,a);
	}
	mutex_unlock(&access_lock);
	if(removed){
		ipcbus_kwatch_cancel(a->watch);
		mm_object_put(a->mm);
		dma_buf_put(a->buf);
		free(a);
	}
}

static int cpu_args(ipcbus_kcall*call,dma_buf**buf,dma_direction*dir){
	ipcbus_view req=ipcbus_kcall_request(call);
	int64_t mode;
	if(ipcbus_view_type(req)!=IPCBUS_TYPE_MAP||ipcbus_view_count(req)!=2||
		ipcbus_kcall_nfiles(call)!=1||
		!ipcbus_view_int(ipcbus_view_get(req,"access"),&mode)||mode<1||mode>3)
		return EINVAL;
	file*fo=ipcbus_kcall_file(call,ipcbus_view_get(req,"buf"));
	if(!fo)return EINVAL;
	*dir=mode==1?DMA_FROM_DEVICE:mode==2?DMA_TO_DEVICE:DMA_BIDIRECTIONAL;
	int r=dma_buf_get_file(fo,mode&2,buf);
	file_unref(fo);
	return r;
}

static int begin_cpu(ipcbus_kcall*call,void*priv){
	(void)priv;
	dma_buf*b;
	dma_direction dir;
	int r=cpu_args(call,&b,&dir);
	if(r)return -r;
	cpu_access*a=zalloc(sizeof(*a));
	if(!a){dma_buf_put(b);return -ENOMEM;}
	a->buf=b;
	a->bus=ipcbus_kcall_bus(call);
	a->mm=ipcbus_kcall_mm(call);
	if(!a->mm||!mm_object_get(a->mm)){dma_buf_put(b);free(a);return -EINVAL;}
	mutex_lock_uninterruptible(&access_lock);
	r=ipcbus_kcall_watch_bus(call,owner_gone,a,&a->watch);
	if(!r)r=ipcbus_kcall_reply_stage(call,NULL,0,NULL,0);
	if(!r)r=dma_buf_begin_cpu_mm(b,a,dir,a->mm);
	if(!r){
		a->next=accesses;
		accesses=a;
		ipcbus_kcall_reply_commit(call);
	}else ipcbus_kcall_reply_discard(call);
	mutex_unlock(&access_lock);
	if(r){
		ipcbus_kwatch_cancel(a->watch);
		mm_object_put(a->mm);
		dma_buf_put(b);
		free(a);
	}
	return -r;
}

static int end_cpu(ipcbus_kcall*call,void*priv){
	(void)priv;
	dma_buf*b;
	dma_direction dir;
	int r=cpu_args(call,&b,&dir);
	if(r)return -r;
	mutex_lock_uninterruptible(&access_lock);
	cpu_access**link=&accesses;
	while(*link&&(*link)->buf!=b)link=&(*link)->next;
	cpu_access*a=*link;
	if(!a||a->bus!=ipcbus_kcall_bus(call)||a->mm!=ipcbus_kcall_mm(call))r=EACCES;
	else if(!(r=dma_buf_end_cpu(b,a,dir)))*link=a->next;
	mutex_unlock(&access_lock);
	if(!r){
		ipcbus_kwatch_cancel(a->watch);
		mm_object_put(a->mm);
		dma_buf_put(a->buf);
		free(a);
	}
	dma_buf_put(b);
	return -r;
}

#ifdef CONFIG_SELFTEST
/* Selftests: runs in a prepare that found the methods unpublished, before it creates them. */
void(*dma_cpu_test_create_hook)(void);
#endif

/* Runs on every lookup under the path, from any number of callers. */
static int cpu_prepare(void){
	const char*path="/kernel/memory/buffers";
	int r=0;
	mutex_lock_uninterruptible(&prepare_lock);
#ifdef CONFIG_SELFTEST
	if(!begin_method&&dma_cpu_test_create_hook)dma_cpu_test_create_hook();
#endif
	/* A create clears its pointer first: a second one would lose the method the first published. */
	if(!begin_method)r=ipcbus_kmethod_create_group(path,"BeginCpu",0,0,0666,begin_cpu,NULL,&begin_method);
	if(!r&&!end_method)r=ipcbus_kmethod_create_group(path,"EndCpu",0,0,0666,end_cpu,NULL,&end_method);
	mutex_unlock(&prepare_lock);
	return r;
}

#ifdef CONFIG_SELFTEST
void dma_cpu_test_unpublish(void){
	ipcbus_kmethod_destroy(begin_method);
	ipcbus_kmethod_destroy(end_method);
	begin_method=end_method=NULL;
}
#endif
REGISTER_IPCBUS_NAMESPACE(dma_cpu_access,"/kernel/memory/buffers",cpu_prepare);
