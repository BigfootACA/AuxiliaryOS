/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS descriptor passing
 *
 * A passed descriptor travels as an in-flight reference, as SCM_RIGHTS
 * does, and is installed in the receiver when ipcbus_recv hands the
 * message over. Bus and epoll handles cannot be passed. Unix sockets may
 * travel here because SCM_RIGHTS rejects bus and epoll handles, preventing
 * cycles through queues outside the Unix socket collector.
 */
#define TAG "ipcbus"
#include"ipcbus-private.h"
#include<kernel/ns/capable.h>

static spinlock inflight_lock=spinlock_initiator;
static size_t inflight;

size_t ipcbus_files_inflight(void){
	size_t count;
	spinlock_lock(&inflight_lock);
	count=inflight;
	spinlock_unlock(&inflight_lock);
	return count;
}

bool ipcbus_file_is_bus(file*fo){
	return fo&&(
		fo->ops==&ipcbus_bus_ops||fo->ops==&ipcbus_channel_ops||
		fo->ops==&ipcbus_sub_ops||fo->ops==&ipcbus_method_ops||
		fo->ops==&ipcbus_async_ops||fo->ops==&ipcbus_property_ops
	);
}

static bool passable(file*fo){
	return !ipcbus_file_is_bus(fo)&&!file_is_epoll(fo);
}

static int account(size_t n){
	int r=0;
	spinlock_lock(&inflight_lock);
	if(inflight+n>IPCBUS_FILES_INFLIGHT_MAX)r=ETOOMANYREFS;
	else inflight+=n;
	spinlock_unlock(&inflight_lock);
	return r;
}

static void drop(file*fo){
	spinlock_lock(&inflight_lock);
	if(!WARN_ON(!inflight))inflight--;
	spinlock_unlock(&inflight_lock);
	file_fd_unref(fo);
	file_unref(fo);
}

// take the caller's descriptors ufds[0..nfds) in flight
int ipcbus_files_get(mm_struct*mm,uintn_t ufds,uint32_t nfds,file**files){
	int32_t fds[IPCBUS_MAX_FDS];
	size_t got=0;
	int r;
	if(!nfds)return 0;
	if(nfds>IPCBUS_MAX_FDS)return EINVAL;
	if(!ufds)return EFAULT;
	if((r=mm_copy_from_user(mm,fds,ufds,nfds*sizeof(fds[0]))))return r;
	if((r=account(nfds)))return r;
	for(;got<nfds;got++){
		file*fo=fd_get_inflight(fds[got]);
		if(!fo){
			r=EBADF;
			break;
		}
		if(!passable(fo)){
			// not counted as taken, the count below covers it
			file_fd_unref(fo);
			file_unref(fo);
			r=EBADF;
			break;
		}
		files[got]=fo;
	}
	if(!r)return 0;
	ipcbus_files_put(files,got);
	// the ones never taken are still counted
	spinlock_lock(&inflight_lock);
	inflight-=nfds-got;
	spinlock_unlock(&inflight_lock);
	return r;
}

void ipcbus_files_put(file*const*files,size_t n){
	for(size_t i=0;i<n;i++)if(files[i])drop(files[i]);
}

/*
 * What each user has waiting in queues, so one that sends and never
 * reads, or sends to one that never reads, runs out alone, as Linux
 * charges SCM_RIGHTS to the sender. CAP_SYS_RESOURCE exempts the sender.
 */
typedef struct uid_charge{
	list node;
	uint32_t uid;
	size_t count;
}uid_charge;

static list_queue charges=list_queue_initiator;

static uid_charge*charge_find_locked(uint32_t uid){
	for(list*l=charges.head;l;l=list_next(l)){
		uid_charge*c=container_of(l,uid_charge,node);
		if(c->uid==uid)return c;
	}
	return NULL;
}

uint64_t ipcbus_files_sender(void)
{
	task*t=task_current();
	return t && t->mm && !task_capable_noaudit(t, NS_CAP_SYS_RESOURCE)?t->euid:UINT64_MAX;
}

int ipcbus_files_charge(uint64_t uid, size_t n)
{
	uid_charge*fresh=NULL,*c;
	int r=0;
	if (uid == UINT64_MAX || !n)
		return 0;
	if (uid > UINT32_MAX)
		return EINVAL;
	for(;;){
		spinlock_lock(&inflight_lock);
		if((c=charge_find_locked(uid))||fresh)break;
		spinlock_unlock(&inflight_lock);
		if(!(fresh=zalloc(sizeof(*fresh))))return ENOMEM;
	}
	if(!c){
		c=fresh;
		fresh=NULL;
		c->uid=uid;
		list_queue_push(&charges,&c->node);
	}
	if(c->count+n>IPCBUS_FILES_UID_MAX)r=ETOOMANYREFS;
	else c->count+=n;
	if(!c->count){
		list_queue_remove(&charges,&c->node);
		fresh=c;
	}
	spinlock_unlock(&inflight_lock);
	free(fresh);
	return r;
}

void ipcbus_files_uncharge(uint64_t uid, size_t n)
{
	uid_charge*c,*gone=NULL;
	if (uid == UINT64_MAX || !n)
		return;
	if (uid > UINT32_MAX)
		return;
	spinlock_lock(&inflight_lock);
	if((c=charge_find_locked(uid))&&!WARN_ON(c->count<n)&&!(c->count-=n)){
		list_queue_remove(&charges,&c->node);
		gone=c;
	}
	spinlock_unlock(&inflight_lock);
	free(gone);
}

// a second set of in-flight references, for one more receiver
int ipcbus_files_dup(file*const*files,size_t n,file***out){
	file**dup;
	int r;
	*out=NULL;
	if(!n)return 0;
	/* Receive reserves its result numbers beside the in-flight references. */
	if(!(dup=zalloc((sizeof(*dup)+sizeof(int32_t))*n)))return ENOMEM;
	if((r=account(n))){
		free(dup);
		return r;
	}
	for(size_t i=0;i<n;i++){
		dup[i]=file_ref(files[i]);
		file_fd_ref(dup[i]);
	}
	*out=dup;
	return 0;
}

/*
 * Check a message from a process, now in kernel memory where nobody else
 * can change it, and make the descriptors that go with it: the sender's
 * own for FD values, and for each SHM value a window with the rights it
 * asked for, its offset written back into the message as one within the
 * window. On success out holds in-flight references, as ipcbus_files_dup
 * gives, for the caller to put.
 */
int ipcbus_prepare(uint8_t*data,size_t len,file*const*files,uint16_t nfiles,file**out){
	ipcbus_value_check_info info={.nfds=nfiles};
	uint16_t done=0;
	int r;
	if((r=ipcbus_value_check(data,len,&info)))return r;
	if(!nfiles)return 0;
	if((r=account(nfiles)))return r;
	for(;done<nfiles;done++){
		uint32_t bit=UINT32_C(1)<<done;
		file*fo;
		if((r=security_ipcbus_fd_pass(files[done])))break;
		if(info.shm&bit){
			uint8_t*at=data+info.shm_at[done];
			uint64_t offset,size,inner;
			memcpy(&offset,at+8,sizeof(offset));
			memcpy(&size,at+16,sizeof(size));
			if((r=ipcbus_shm_window(files[done],offset,size,info.shm_write&bit,&fo,&inner)))break;
			memcpy(at+8,&inner,sizeof(inner));
		}else fo=file_ref(files[done]);
		file_fd_ref(fo);
		out[done]=fo;
	}
	if(!r)return 0;
	ipcbus_files_put(out,done);
	spinlock_lock(&inflight_lock);
	inflight-=nfiles-done;
	spinlock_unlock(&inflight_lock);
	return r;
}

/*
 * Install in the calling task, filling fds and returning how many fit.
 * Every in-flight reference is dropped either way: the ones that did not
 * fit are lost, as with a truncated SCM_RIGHTS.
 */
size_t ipcbus_files_reserve(size_t n,int32_t*fds){
	size_t got=0;
	for(int fd;got<n&&(fd=fd_reserve(0))>=0;got++)fds[got]=fd;
	return got;
}

void ipcbus_files_unreserve(const int32_t*fds,size_t n){
	for(size_t i=0;i<n;i++)fd_unreserve(fds[i]);
}

void ipcbus_files_place(file**files,size_t n,const int32_t*fds,size_t nfds,uint32_t flags){
	for(size_t i=0;i<n;i++){
		if(i<nfds){
			file*f=file_ref(files[i]);
			if(fd_install_reserved(fds[i],f,(flags&IPCBUS_CLOEXEC)?FD_CLOEXEC:0)<0)file_unref(f);
		}
		drop(files[i]);
		files[i]=NULL;
	}
}

size_t ipcbus_files_install(file**files,size_t n,uint32_t flags,int32_t*fds){
	size_t installed=0;
	for(size_t i=0;i<n;i++){
		if(installed==i){
			int fd=fd_install(file_ref(files[i]),0,(flags&IPCBUS_CLOEXEC)?FD_CLOEXEC:0);
			if(fd>=0)fds[installed++]=fd;
			else file_unref(files[i]);
		}
		drop(files[i]);
		files[i]=NULL;
	}
	return installed;
}
