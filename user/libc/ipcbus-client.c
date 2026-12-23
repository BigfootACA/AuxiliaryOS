/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS with callbacks, see <ipcbus.h>
 *
 * Each subscription, method, property and asynchronous call has a record
 * here, in a slot of its bus, and the slot with its generation is the
 * cookie the kernel echoes back with every message for it. A record whose
 * handle is closed is marked dead and only freed when no ipcbus_poll is
 * dispatching, since a batch already taken from the kernel may still name
 * it; freed, its slot's generation moves on, so a message that still names
 * it, from a handle another process holds, finds nothing.
 *
 * The space received messages take in the pool is given back with the
 * next receive, so a poll costs one system call however much it handles.
 * Trees are written out through one writer per bus, kept between sends.
 */
#include<aux-log.h>
#include<defines.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<pthread.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/capability.h>
#include<sys/mman.h>
#include<sys/prctl.h>
#include<sys/ipcbus.h>
#include<ipcbus.h>

#define RECV_BATCH 32
#define RELEASE_MAX 64
// an answer this small with no descriptors waits to go out with the next receive
#define REPLY_FOLD_MAX 512

typedef enum rec_kind{
	REC_CHANNEL,
	REC_SUB,
	REC_METHOD,
	REC_ASYNC,
	REC_PROPERTY,
	REC_DEATH,
}rec_kind;

typedef struct ipcbus_lib ipcbus_lib;

typedef struct ipcbus_rec{
	struct ipcbus_rec*next;
	ipcbus_lib*lib;
	rec_kind kind;
	int fd;
	union{
		ipcbus_event_cb event;
		ipcbus_method_cb method;
		ipcbus_done_cb done;
		ipcbus_property_cb property;
	}cb;
	void*userdata;
	ipcbus_event_cb cancel;
	bool dead;
	// asynchronous calls: when to give up, on the monotonic clock in ms, and the next to
	uint64_t deadline;
	struct ipcbus_rec*tnext;
	// methods: what a call to ourselves would name
	char*path;
	char*name;
	// what the kernel echoes back for it: its slot, and the slot's generation above
	uint64_t cookie;
	// a death link: the owner to watch, its cleanup, and whether it ran
	uint64_t owner_epoch;
	ipcbus_death_cb death;
	bool fired;
	int owner_status,owner_query;
}ipcbus_rec;

struct ipcbus_lib{
	ipcbus_lib*next;
	int fd;
	uint64_t id;
	/*
	 * The process that made it. A child forked from it holds the same
	 * connection, its queue and its pool, with a copy of what was waiting
	 * to be released: using it there would take the parent's messages and
	 * release what the parent will release again. In a child it is no bus.
	 */
	pid_t owner;
	const uint8_t*pool;
	size_t pool_size;
	uid_t map_uid;
	gid_t map_gid;
	uint64_t map_epoch;
	ipcbus_rec*recs;
	/*
	 * Records by slot, and each slot's generation, which goes up when its
	 * record is freed: a message for a record that is gone, from a handle
	 * a forked child still holds, names nothing rather than freed memory.
	 */
	ipcbus_rec**slots;
	uint32_t*slot_gen;
	uint32_t nslots;
	// slots free to take, as a stack as long as slots
	uint32_t*free_slots;
	uint32_t nfree;
	// asynchronous calls that can time out, soonest first
	ipcbus_rec*timed;
	// records dead but not freed yet
	unsigned ndead;
	uint32_t release[RELEASE_MAX];
	unsigned nrelease;
	int timeout_ms;
	// permission bits of the objects made from now on, -1 for the kernel's
	int mode;
	unsigned dispatching;
	// trees are written here before they go
	ipcbus_writer scratch;
	/*
	 * One answer dispatch made for a callback that gave none, sent with the
	 * receive that follows, or before the next message is dispatched;
	 * folding while dispatch makes it.
	 */
	bool folding;
	bool reply_pending;
	bool reply_secret;
	struct ipcbus_reply_args reply;
	uint64_t reply_data[REPLY_FOLD_MAX/8];
};

struct ipcbus_call{
	/*
	 * The bus by its descriptor and by the kernel's id for it, which no
	 * other bus is ever given: a call kept past its bus's end would else
	 * be answered on whatever bus took the number next, to a call of
	 * someone else's with the same id there.
	 */
	int bus;
	uint64_t bus_id;
	uint64_t id;
	bool answered;
	bool deferred;
	bool heap;
	bool secret;
	// a one way call: answering it does nothing
	bool noreply;
};

// a message ready to go: the encoded value and the descriptors it names
typedef struct payload{
	const void*data;
	size_t len;
	const int*fds;
	unsigned nfds;
}payload;

/*
 * Shared by every bus, each of which may be another thread's: table_lock
 * keeps them whole, while what they point at is the owning thread's.
 */
static pthread_mutex_t table_lock=PTHREAD_MUTEX_INITIALIZER;
static ipcbus_lib*buses;
static uint64_t credential_epoch;
// the live record of each handle, by descriptor number, across buses
static ipcbus_rec**by_fd;
static size_t by_fd_cap;

static uint64_t now_ms(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts))return 0;
	return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}

extern int __pthread_cached_pid(void);

/*
 * Who may use a bus: the process that made it, not a child forked since.
 * Every lookup asks, so the id the thread records, which fork renews,
 * stands in for a getpid syscall each time.
 */
static pid_t bus_owner_pid(void){
	int cached=__pthread_cached_pid();
	return cached>0?(pid_t)cached:getpid();
}

void __ipcbus_credentials_changed(void){
	__atomic_add_fetch(&credential_epoch,1,__ATOMIC_RELEASE);
}

/*
 * A credential change replaces the kernel's view of the pool with zeroes.
 * Map the bus again for the new ids when it carries no privileged data.
 */
static int refresh_pool(ipcbus_lib*lib){
	uid_t uid=geteuid();
	gid_t gid=getegid();
	uint64_t epoch=__atomic_load_n(&credential_epoch,__ATOMIC_ACQUIRE);
	int error=0;
	if(uid==lib->map_uid&&gid==lib->map_gid&&epoch==lib->map_epoch)return 0;
	pthread_mutex_lock(&table_lock);
	if(uid!=lib->map_uid||gid!=lib->map_gid||epoch!=lib->map_epoch){
		void*pool=mmap(NULL,lib->pool_size,PROT_READ,MAP_SHARED,lib->fd,0);
		if(pool==MAP_FAILED)error=errno;
		else{
			void*old=(void*)lib->pool;
			lib->pool=pool;
			lib->map_uid=uid;
			lib->map_gid=gid;
			lib->map_epoch=epoch;
			munmap(old,lib->pool_size);
		}
	}
	pthread_mutex_unlock(&table_lock);
	if(error)errno=error;
	return error?-1:0;
}

static ipcbus_lib*find_bus(int fd){
	ipcbus_lib*lib;
	pthread_mutex_lock(&table_lock);
	for(lib=buses;lib&&lib->fd!=fd;lib=lib->next);
	pthread_mutex_unlock(&table_lock);
	if(lib&&lib->owner!=bus_owner_pid())lib=NULL;
	/* A privileged pool stays revoked; what arrives in it is refused. */
	if(lib)(void)refresh_pool(lib);
	if(!lib)errno=EBADF;
	return lib;
}

/*
 * The kernel puts every payload past its header, so a smaller offset means the
 * view is gone: all zeroes after a change of ids, a sender of uid 0 included.
 * The header is copied out and checked again, so what is used was all there.
 */
static bool read_header(ipcbus_lib*lib,size_t off,struct ipcbus_msg_hdr*hdr){
	static bool warned;
	int saved=errno;
	for(int attempt=0;attempt<2;attempt++){
		const struct ipcbus_msg_hdr*h=(const void*)(lib->pool+off);
		memcpy(hdr,h,sizeof(*hdr));
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
		if(hdr->payload_off>=sizeof(*hdr)&&
			__atomic_load_n(&h->payload_off,__ATOMIC_RELAXED)>=sizeof(*hdr))return true;
		// a callback may have changed the ids since the bus was looked up
		if(refresh_pool(lib))break;
	}
	if(!__atomic_exchange_n(&warned,true,__ATOMIC_RELAXED))
		(void)aux_log(AUX_LOG_WARN,"ipcbus","pool is not readable as uid %u, messages are refused",(unsigned)geteuid());
	errno=saved;
	return false;
}

static ipcbus_rec*find_rec(int fd,ipcbus_lib**owner){
	ipcbus_rec*rec;
	pthread_mutex_lock(&table_lock);
	rec=fd>=0&&(size_t)fd<by_fd_cap?by_fd[fd]:NULL;
	pthread_mutex_unlock(&table_lock);
	if(!rec||rec->dead||rec->lib->owner!=bus_owner_pid()){
		errno=EBADF;
		return NULL;
	}
	if(owner)*owner=rec->lib;
	return rec;
}

// the record now has its handle; false when it cannot be found by it
static bool rec_open(ipcbus_rec*rec,int fd){
	bool ok=true;
	pthread_mutex_lock(&table_lock);
	if((size_t)fd>=by_fd_cap){
		size_t cap=by_fd_cap?by_fd_cap:64;
		ipcbus_rec**grown;
		while(cap<=(size_t)fd)cap*=2;
		if((ok=(grown=realloc(by_fd,cap*sizeof(*grown)))!=NULL)){
			memset(grown+by_fd_cap,0,(cap-by_fd_cap)*sizeof(*grown));
			by_fd=grown;
			by_fd_cap=cap;
		}
	}
	if(ok){
		by_fd[fd]=rec;
		rec->fd=fd;
	}
	pthread_mutex_unlock(&table_lock);
	return ok;
}

// the handle no longer finds rec
static void rec_unlist(ipcbus_rec*rec){
	pthread_mutex_lock(&table_lock);
	if(rec->fd>=0&&(size_t)rec->fd<by_fd_cap&&by_fd[rec->fd]==rec)by_fd[rec->fd]=NULL;
	pthread_mutex_unlock(&table_lock);
}

static void untime(ipcbus_rec*rec){
	for(ipcbus_rec**at=&rec->lib->timed;*at;at=&(*at)->tnext)if(*at==rec){
		*at=rec->tnext;
		rec->tnext=NULL;
		break;
	}
}

// in deadline order, soonest first
static void time_rec(ipcbus_rec*rec){
	ipcbus_rec**at=&rec->lib->timed;
	while(*at&&(*at)->deadline<=rec->deadline)at=&(*at)->tnext;
	rec->tnext=*at;
	*at=rec;
}

/*
 * A record whose handle is closed or done with: no longer found, and freed
 * by the next sweep once no batch can still name it.
 */
static void kill_rec(ipcbus_rec*rec){
	if(rec->dead)return;
	rec->dead=true;
	rec_unlist(rec);
	if(rec->deadline)untime(rec);
	rec->lib->ndead++;
}

static void free_rec(ipcbus_rec*rec){
	ipcbus_lib*lib=rec->lib;
	uint32_t slot=(uint32_t)rec->cookie;
	// the slot's next record has another generation, so this one's cookie names nothing
	lib->slots[slot]=NULL;
	if(!++lib->slot_gen[slot])lib->slot_gen[slot]=1;
	lib->free_slots[lib->nfree++]=slot;
	free(rec->path);
	free(rec->name);
	free(rec);
}

// the record a cookie names, NULL when it is gone
static ipcbus_rec*rec_of_cookie(ipcbus_lib*lib,uint64_t cookie){
	uint32_t slot=(uint32_t)cookie;
	if(slot>=lib->nslots||lib->slot_gen[slot]!=(uint32_t)(cookie>>32))return NULL;
	return lib->slots[slot];
}

static bool take_slot(ipcbus_lib*lib,ipcbus_rec*rec){
	uint32_t slot;
	if(!lib->nfree){
		uint32_t cap=lib->nslots?lib->nslots*2:16,*gen,*free_slots;
		ipcbus_rec**slots;
		if(cap<=lib->nslots)return false;
		if(!(slots=realloc(lib->slots,cap*sizeof(*slots))))return false;
		lib->slots=slots;
		if(!(gen=realloc(lib->slot_gen,cap*sizeof(*gen))))return false;
		lib->slot_gen=gen;
		if(!(free_slots=realloc(lib->free_slots,cap*sizeof(*free_slots))))return false;
		lib->free_slots=free_slots;
		// the new ones free, the lowest taken first
		for(uint32_t i=cap;i>lib->nslots;i--){
			slots[i-1]=NULL;
			gen[i-1]=1;
			free_slots[lib->nfree++]=i-1;
		}
		lib->nslots=cap;
	}
	slot=lib->free_slots[--lib->nfree];
	lib->slots[slot]=rec;
	rec->cookie=(uint64_t)lib->slot_gen[slot]<<32|slot;
	return true;
}

// free dead records, once no batch can still name them
static void sweep(ipcbus_lib*lib){
	if(lib->dispatching||!lib->ndead)return;
	for(ipcbus_rec**at=&lib->recs;*at;){
		ipcbus_rec*rec=*at;
		if(!rec->dead){
			at=&rec->next;
			continue;
		}
		*at=rec->next;
		free_rec(rec);
	}
	lib->ndead=0;
}

static ipcbus_rec*new_rec(ipcbus_lib*lib,rec_kind kind,void*userdata){
	ipcbus_rec*rec=calloc(1,sizeof(*rec));
	if(!rec)return NULL;
	if(!take_slot(lib,rec)){
		free(rec);
		errno=ENOMEM;
		return NULL;
	}
	rec->lib=lib;
	rec->kind=kind;
	rec->fd=-1;
	rec->userdata=userdata;
	rec->next=lib->recs;
	lib->recs=rec;
	return rec;
}

// a record made for a handle that failed to come
static void drop_rec(ipcbus_rec*rec){
	ipcbus_lib*lib=rec->lib;
	int err=errno;
	kill_rec(rec);
	sweep(lib);
	errno=err;
}

/*
 * Give a new handle its record. Closing the handle again when it cannot
 * be found by it keeps the two from ever disagreeing.
 */
static int rec_handle(ipcbus_rec*rec,int fd){
	if(fd<0){
		drop_rec(rec);
		return -1;
	}
	if(!rec_open(rec,fd)){
		close(fd);
		errno=ENOMEM;
		drop_rec(rec);
		return -1;
	}
	return fd;
}

static void flush_release(ipcbus_lib*lib){
	struct ipcbus_recv_args a={
		.release=(uintptr_t)lib->release,
		.nrelease=lib->nrelease,
	};
	if(!lib->nrelease)return;
	(void)ipcbus_sys_recv(lib->fd,&a);
	lib->nrelease=0;
}

static void queue_release(ipcbus_lib*lib,uint32_t handle){
	if(!handle)return;
	if(lib->nrelease>=RELEASE_MAX)flush_release(lib);
	lib->release[lib->nrelease++]=handle;
}

// close what came with a message and was not taken over
static void close_untaken(const ipcbus_fdset*fds){
	for(uint32_t i=0;i<fds->count;i++)
		if(!(fds->taken&(UINT32_C(1)<<i))&&fds->fds[i]>=0)close(fds->fds[i]);
}

static int from_writer(ipcbus_writer*w,payload*p){
	int r;
	if(!w){
		errno=EINVAL;
		return -1;
	}
	if((r=ipcbus_writer_finish(w,&p->data,&p->len))){
		errno=r;
		return -1;
	}
	p->fds=w->fds;
	p->nfds=w->nfds;
	return 0;
}

// a tree written out through the bus's own writer; no tree is NULL
static int from_tree(ipcbus_lib*lib,const ipcbus_value*v,payload*p){
	*p=(payload){0};
	if(!v)return 0;
	ipcbus_writer_reset(&lib->scratch);
	ipcbus_value_write(v,&lib->scratch);
	return from_writer(&lib->scratch,p);
}

static int import_bus(int fd){
	struct ipcbus_info info;
	ipcbus_lib*lib;
	void*pool;
	int err;
	if(ipcbus_sys_ctl(fd,IPCBUS_CTL_INFO,&info)<0)goto fail;
	pool=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,fd,0);
	if(pool==MAP_FAILED)goto fail;
	if(!(lib=calloc(1,sizeof(*lib)))){
		munmap(pool,info.pool_size);
		errno=ENOMEM;
		goto fail;
	}
	lib->fd=fd;
	lib->id=info.bus;
	lib->owner=bus_owner_pid();
	lib->pool=pool;
	lib->pool_size=info.pool_size;
	lib->map_uid=geteuid();
	lib->map_gid=getegid();
	lib->map_epoch=__atomic_load_n(&credential_epoch,__ATOMIC_ACQUIRE);
	lib->timeout_ms=IPCBUS_DEFAULT_TIMEOUT_MS;
	lib->mode=-1;
	ipcbus_writer_init(&lib->scratch,NULL,0);
	pthread_mutex_lock(&table_lock);
	lib->next=buses;
	buses=lib;
	pthread_mutex_unlock(&table_lock);
	return fd;
	fail:
	err=errno;
	close(fd);
	errno=err;
	return -1;
}

int ipcbus_import(int fd){
	int owned=fcntl(fd,F_DUPFD_CLOEXEC,0);
	return owned<0?-1:import_bus(owned);
}

int ipcbus_import_service(void){
	const char*value=getenv("ESYSMGR_BUS_FD");
	char*end;
	if(!value||!*value){errno=ENXIO;return -1;}
	long fd=strtol(value,&end,10);
	if(*end||fd<3||fd>INT_MAX){errno=EINVAL;return -1;}
	int bus=ipcbus_import((int)fd);
	if(bus>=0)close((int)fd);
	return bus;
}

int ipcbus_create_ex(uint32_t flags,uint32_t pool_size){
	int fd=ipcbus_sys_create(flags,pool_size);
	return fd<0?-1:import_bus(fd);
}

int ipcbus_create(void){
	return ipcbus_create_ex(IPCBUS_CLOEXEC,0);
}

int ipcbus_destroy(int bus){
	ipcbus_lib*lib=find_bus(bus);
	if(!lib)return -1;
	if(lib->dispatching){
		errno=EBUSY;
		return -1;
	}
	pthread_mutex_lock(&table_lock);
	for(ipcbus_lib**at=&buses;*at;at=&(*at)->next)if(*at==lib){
		*at=lib->next;
		break;
	}
	pthread_mutex_unlock(&table_lock);
	// a call still waiting hears it ends, with ECANCELED, so what it was given to its callback is not lost
	lib->dispatching++;
	for(ipcbus_rec*rec=lib->recs;rec;rec=rec->next)if(rec->kind==REC_ASYNC&&!rec->dead&&rec->fd>=0){
		ipcbus_message msg={.type=IPCBUS_MSG_REPLY,.error=ECANCELED};
		int fd=rec->fd;
		kill_rec(rec);
		close(fd);
		rec->cb.done(lib->fd,fd,&msg,rec->userdata);
	}
	lib->dispatching--;
	flush_release(lib);
	if(lib->reply_secret)explicit_bzero(lib->reply_data,sizeof(lib->reply_data));
	while(lib->recs){
		ipcbus_rec*rec=lib->recs;
		lib->recs=rec->next;
		if(!rec->dead&&rec->fd>=0){
			rec_unlist(rec);
			close(rec->fd);
		}
		free_rec(rec);
	}
	free(lib->slots);
	free(lib->slot_gen);
	free(lib->free_slots);
	ipcbus_writer_fini(&lib->scratch);
	munmap((void*)lib->pool,lib->pool_size);
	close(lib->fd);
	free(lib);
	return 0;
}

int ipcbus_close(int handle){
	ipcbus_lib*lib;
	ipcbus_rec*rec=find_rec(handle,&lib);
	if(!rec)return -1;
	if(rec->kind==REC_DEATH&&rec->owner_query>=0){
		int query=rec->owner_query;
		rec->owner_query=-1;
		ipcbus_close(query);
	}
	kill_rec(rec);
	close(rec->fd);
	sweep(lib);
	return 0;
}

/*
 * Kept as the kernel takes it, 0 for no end, as ipcbus_result.timeout_ms
 * is turned into for one call: given 0, the default, rather than for good.
 */
void ipcbus_set_timeout(int bus,int timeout_ms){
	ipcbus_lib*lib=find_bus(bus);
	if(lib)lib->timeout_ms=timeout_ms?(timeout_ms<0?0:timeout_ms):IPCBUS_DEFAULT_TIMEOUT_MS;
}

int ipcbus_peer_capable(const ipcbus_message*message,uint32_t cap){
	if(!message||cap>=64)return 0;
	return (message->caps&(UINT64_C(1)<<cap))!=0;
}

bool ipcbus_peer_in_group(const ipcbus_message*message,gid_t group){
	if(!message)return false;
	if(message->uid==0)return true;
	if(message->gid==group)return true;
	for(uint32_t index=0;index<message->ngroups&&index<IPCBUS_MAX_GROUPS;index++)
		if(message->groups[index]==group)return true;
	return false;
}

static bool unit_listed(const char*unit,const char*list){
	size_t length;
	if(!unit||!unit[0]||!list)return false;
	length=strlen(unit);
	for(const char*item=list;*item;){
		size_t span=strcspn(item,",");
		if(span==length&&!memcmp(item,unit,length))return true;
		item+=span;
		if(*item==',')item++;
	}
	return false;
}

bool ipcbus_peer_admin_or_unit(const ipcbus_message*message,const char*env){
	if(!message||message->uid||message->ruid)return false;
	switch(message->role){
		case AUX_ROLE_ADMIN:return ipcbus_peer_capable(message,CAP_SYS_ADMIN);
		case AUX_ROLE_SERVICE:return unit_listed(message->role_unit,env?getenv(env):NULL);
		default:return false;
	}
}

static int peer_cgroup(int bus,const ipcbus_message*message,uint32_t kind,
	const char*unit,const char*display,const char*component){
	struct ipcbus_peer_cgroup_args args = {
		.handle = message ? message->handle : 0,
		.kind = kind,
		.identity = message ? message->identity : 0,
		.receiver_bus = message ? message->receiver_bus : 0,
		.unit = (uint64_t)(uintptr_t)unit,
		.component = (uint64_t)(uintptr_t)component,
		.display = (uint64_t)(uintptr_t)display,
	};
	if(!message||!message->handle||!unit||
		(kind!=IPCBUS_PEER_UNIT&&!component)||
		(kind==IPCBUS_PEER_DISPLAY_COMPONENT&&!display)){
		errno=EINVAL;
		return 0;
	}
	return ipcbus_sys_ctl(bus,IPCBUS_CTL_PEER_CGROUP,&args)>0;
}

int ipcbus_peer_in_unit(int bus,const ipcbus_message*message,const char*unit){
	return peer_cgroup(bus,message,IPCBUS_PEER_UNIT,unit,NULL,NULL);
}

int ipcbus_peer_component(int bus,const ipcbus_message*message,
	const char*unit,const char*component){
	return peer_cgroup(bus,message,IPCBUS_PEER_COMPONENT,unit,NULL,component);
}

int ipcbus_peer_display_component(int bus,const ipcbus_message*message,
	const char*unit,const char*display,const char*component){
	return peer_cgroup(bus,message,IPCBUS_PEER_DISPLAY_COMPONENT,unit,display,component);
}

int ipcbus_set_mode(int bus,int mode){
	ipcbus_lib*lib=find_bus(bus);
	if(!lib)return -1;
	if(mode<-1||mode>0777){
		errno=EINVAL;
		return -1;
	}
	lib->mode=mode;
	return 0;
}

// the mode a new object of lib's asks for, in flags and mode
static void object_mode(const ipcbus_lib*lib,uint32_t*flags,uint32_t*mode){
	if(lib->mode<0)return;
	*flags|=IPCBUS_REG_MODE;
	*mode=(uint32_t)lib->mode;
}

int ipcbus_chmod(int handle,mode_t mode){
	struct ipcbus_perm_args a={.flags=IPCBUS_PERM_MODE,.mode=mode};
	return ipcbus_sys_ctl(handle,IPCBUS_CTL_SET_PERM,&a);
}

int ipcbus_chown(int handle,uid_t uid,gid_t gid){
	struct ipcbus_perm_args a={.uid=uid,.gid=gid};
	if(uid!=(uid_t)-1)a.flags|=IPCBUS_PERM_OWNER;
	if(gid!=(gid_t)-1)a.flags|=IPCBUS_PERM_GROUP;
	return ipcbus_sys_ctl(handle,IPCBUS_CTL_SET_PERM,&a);
}

int ipcbus_set_acl(int handle,const void*acl,size_t len){
	struct ipcbus_perm_args a={.flags=IPCBUS_PERM_ACL,.acl=(uintptr_t)acl,.acl_len=(uint32_t)len};
	if(len>UINT32_MAX){
		errno=E2BIG;
		return -1;
	}
	return ipcbus_sys_ctl(handle,IPCBUS_CTL_SET_PERM,&a);
}

int ipcbus_set_owner_bus(int handle,uint64_t bus){
	struct ipcbus_owner_bus_args a={.bus=bus};
	return ipcbus_sys_ctl(handle,IPCBUS_CTL_OWNER_BUS,&a);
}

int ipcbus_set_peer_bus(int handle,uint64_t bus){
	struct ipcbus_peer_bus_args a={.bus=bus};
	return ipcbus_sys_ctl(handle,IPCBUS_CTL_PEER_BUS,&a);
}

int ipcbus_get_perm(int handle,uid_t*uid,gid_t*gid,mode_t*mode,void*acl,size_t*len){
	struct ipcbus_perm_args a={.acl=(uintptr_t)acl,.acl_len=len?(uint32_t)MIN(*len,(size_t)UINT32_MAX):0};
	int r=ipcbus_sys_ctl(handle,IPCBUS_CTL_GET_PERM,&a);
	// the list's length is there even when it did not fit
	if(len&&(!r||errno==ERANGE))*len=a.acl_len;
	if(r)return r;
	if(uid)*uid=a.uid;
	if(gid)*gid=a.gid;
	if(mode)*mode=a.mode;
	return 0;
}

static int do_register(int bus,const char*path,const char*name,rec_kind kind,
	uint32_t flags,bool explicit_mode,uint32_t mode,void*cb,void*userdata){
	struct ipcbus_reg_args a={.path=(uintptr_t)path,.name=(uintptr_t)name,.flags=IPCBUS_CLOEXEC|flags};
	ipcbus_lib*lib=find_bus(bus);
	ipcbus_rec*rec;
	int fd;
	if(!lib)return -1;
	if(kind!=REC_SUB){
		if(explicit_mode){
			a.flags|=IPCBUS_REG_MODE;
			a.mode=mode;
		}else object_mode(lib,&a.flags,&a.mode);
	}
	if(!(rec=new_rec(lib,kind,userdata))){
		errno=ENOMEM;
		return -1;
	}
	a.cookie=rec->cookie;
	switch(kind){
		case REC_CHANNEL:fd=ipcbus_sys_channel(bus,&a);break;
		case REC_SUB:
			rec->cb.event=(ipcbus_event_cb)cb;
			fd=ipcbus_sys_subscribe(bus,&a);
		break;
		default:
			rec->cb.method=(ipcbus_method_cb)cb;
			if(!(rec->path=strdup(path))||!(rec->name=strdup(name))){
				errno=ENOMEM;
				fd=-1;
				break;
			}
			fd=ipcbus_sys_method(bus,&a);
		break;
	}
	return rec_handle(rec,fd);
}

int ipcbus_create_channel(int bus,const char*path,const char*name){
	return do_register(bus,path,name,REC_CHANNEL,0,false,0,NULL,NULL);
}

int ipcbus_subscribe(int bus,const char*path,const char*name,ipcbus_event_cb cb,void*userdata){
	if(!cb){
		errno=EINVAL;
		return -1;
	}
	return do_register(bus,path,name,REC_SUB,0,false,0,(void*)cb,userdata);
}

static int subscribe_flags(int bus,const char*path,const char*name,uint32_t flags,ipcbus_event_cb cb,void*userdata){
	if(!cb){
		errno=EINVAL;
		return -1;
	}
	return do_register(bus,path,name,REC_SUB,flags,false,0,(void*)cb,userdata);
}

/* A death link's cleanup, once: it is the caller's to unlink afterwards. */
static void death_fire(ipcbus_rec*rec){
	if(rec->fired)return;
	rec->fired=true;
	rec->death(rec->userdata);
}

/* Only a complete, successful list can establish absence or replacement. */
static int death_owner(ipcbus_rec*rec,int error,int status,ipcbus_view value){
	int64_t owner=0,kind=0;
	if(error||status<0||ipcbus_view_type(value)!=IPCBUS_TYPE_ARRAY)return EAGAIN;
	for(size_t index=0;index<ipcbus_view_count(value);index++){
		ipcbus_view entry=ipcbus_view_at(value,index);
		const char*path=ipcbus_view_string(ipcbus_view_get(entry,"path"),NULL);
		const char*name=ipcbus_view_string(ipcbus_view_get(entry,"name"),NULL);
		if(!path||!name||!ipcbus_view_int(ipcbus_view_get(entry,"kind"),&kind)||
			!ipcbus_view_int(ipcbus_view_get(entry,"bus"),&owner))return EAGAIN;
		if(!strcmp(path,rec->path)&&!strcmp(name,rec->name)&&kind==IPCBUS_OBJ_METHOD)
			return (uint64_t)owner==rec->owner_epoch?0:ESRCH;
	}
	return ESRCH;
}

static void death_checked(int bus,int query,const ipcbus_message*msg,void*userdata){
	ipcbus_rec*rec=userdata;
	(void)bus;(void)query;
	rec->owner_query=-1;
	if(rec->dead||rec->fired)return;
	rec->owner_status=death_owner(rec,msg->error,msg->status,msg->value);
	if(rec->owner_status==ESRCH)death_fire(rec);
}

int ipcbus_death_refresh(int link){
	ipcbus_lib*lib;
	ipcbus_rec*rec=find_rec(link,&lib);
	if(!rec||rec->kind!=REC_DEATH)return EINVAL;
	if(rec->fired)return ESRCH;
	if(rec->owner_query>=0)return EINPROGRESS;
	rec->owner_status=EAGAIN;
	ipcbus_value*args=ipcbus_value_map();
	if(!args||ipcbus_value_set(args,"prefix",ipcbus_value_string(rec->path))){
		ipcbus_value_free(args);
		return EAGAIN;
	}
	rec->owner_query=ipcbus_call_method_async(lib->fd,"/bus","List",args,100,death_checked,rec);
	ipcbus_value_free(args);
	return rec->owner_query<0?EAGAIN:EINPROGRESS;
}

int ipcbus_death_status(int link){
	ipcbus_lib*lib;
	ipcbus_rec*rec=find_rec(link,&lib);
	if(!rec||rec->kind!=REC_DEATH)return EINVAL;
	if(rec->fired)return ESRCH;
	if(rec->owner_query>=0)return EINPROGRESS;
	return rec->owner_status;
}

/*
 * HANGUP and LOST are the owner's loss. An UP rechecks the owner: the same
 * bus is alive, a different or absent owner is a death, not a resurrection.
 */
static void death_dispatch(ipcbus_lib*lib,ipcbus_rec*rec,const ipcbus_message*msg){
	if(rec->fired)return;
	if(msg->type==IPCBUS_MSG_HANGUP||msg->type==IPCBUS_MSG_LOST)death_fire(rec);
	else if(msg->type==IPCBUS_MSG_UP){
		if(rec->owner_query>=0){
			int query=rec->owner_query;
			rec->owner_query=-1;
			ipcbus_close(query);
		}
		(void)ipcbus_death_refresh(rec->fd);
	}
	(void)lib;
}

static int death_link(int bus,const char*path,const char*member,
	uint64_t owner_epoch,ipcbus_death_cb cleanup,void*userdata,bool async){
	struct ipcbus_reg_args a={
		.path=(uintptr_t)path,.name=(uintptr_t)member,
		.flags=IPCBUS_CLOEXEC|IPCBUS_REG_METHOD,
	};
	ipcbus_lib*lib=find_bus(bus);
	ipcbus_rec*rec;
	int fd;
	if(!lib||!path||!*path||!member||!*member||!cleanup||!owner_epoch){
		errno=EINVAL;
		return -1;
	}
	if(!(rec=new_rec(lib,REC_DEATH,userdata))){
		errno=ENOMEM;
		return -1;
	}
	a.cookie=rec->cookie;
	rec->death=cleanup;
	rec->owner_epoch=owner_epoch;
	rec->owner_status=EAGAIN;
	rec->owner_query=-1;
	if(!(rec->path=strdup(path))||!(rec->name=strdup(member))){
		drop_rec(rec);
		errno=ENOMEM;
		return -1;
	}
	/* Subscribe before reading the owner: a loss in between is not missed. */
	if((fd=rec_handle(rec,ipcbus_sys_subscribe(bus,&a)))<0)return -1;
	if(async){
		(void)ipcbus_death_refresh(fd);
		return fd;
	}
	ipcbus_result reply={.timeout_ms=100};
	int error=ipcbus_list(bus,path,&reply)<0?errno:0;
	rec->owner_status=death_owner(rec,error,reply.status,reply.value);
	ipcbus_result_release(bus,&reply);
	if(rec->owner_status){
		error=rec->owner_status;
		ipcbus_close(fd);
		errno=error==ESRCH?ECONNRESET:EAGAIN;
		return -1;
	}
	return fd;
}

int ipcbus_link_to_death(int bus,const char*path,const char*member,
	uint64_t owner_epoch,ipcbus_death_cb cleanup,void*userdata){
	return death_link(bus,path,member,owner_epoch,cleanup,userdata,false);
}

int ipcbus_link_to_death_async(int bus,const char*path,const char*member,
	uint64_t owner_epoch,ipcbus_death_cb cleanup,void*userdata){
	return death_link(bus,path,member,owner_epoch,cleanup,userdata,true);
}

void ipcbus_unlink_to_death(int link){
	ipcbus_lib*lib;
	ipcbus_rec*rec=find_rec(link,&lib);
	if(!rec||rec->kind!=REC_DEATH)return;
	rec->fired=true;
	ipcbus_close(link);
}

int ipcbus_watch_property(int bus,const char*path,const char*name,ipcbus_event_cb cb,void*userdata){
	return subscribe_flags(bus,path,name,IPCBUS_REG_PROPERTY,cb,userdata);
}

int ipcbus_watch_method(int bus,const char*path,const char*name,ipcbus_event_cb cb,void*userdata){
	return subscribe_flags(bus,path,name,IPCBUS_REG_METHOD,cb,userdata);
}

int ipcbus_subscribe_prefix(int bus,const char*prefix,ipcbus_event_cb cb,void*userdata){
	return subscribe_flags(bus,prefix,NULL,IPCBUS_REG_PREFIX,cb,userdata);
}

int ipcbus_watch_properties(int bus,const char*prefix,ipcbus_event_cb cb,void*userdata){
	return subscribe_flags(bus,prefix,NULL,IPCBUS_REG_PREFIX|IPCBUS_REG_PROPERTY,cb,userdata);
}

int ipcbus_watch_names(int bus,const char*prefix,ipcbus_event_cb cb,void*userdata){
	return subscribe_flags(bus,prefix,NULL,IPCBUS_REG_NAMES,cb,userdata);
}

int ipcbus_monitor(int bus,const char*prefix,ipcbus_event_cb cb,void*userdata){
	return subscribe_flags(bus,prefix,NULL,IPCBUS_REG_MONITOR,cb,userdata);
}

int ipcbus_activator(int bus,const char*prefix,ipcbus_event_cb cb,void*userdata){
	return subscribe_flags(bus,prefix,NULL,IPCBUS_REG_ACTIVATOR,cb,userdata);
}

int ipcbus_activation_failed(int activator,const char*path,const char*name,int error){
	struct ipcbus_activate_failed f={.path=(uintptr_t)path,.name=(uintptr_t)name,.error=error};
	return ipcbus_sys_ctl(activator,IPCBUS_CTL_ACTIVATE_FAILED,&f)<0?-1:0;
}

int ipcbus_create_method(int bus,const char*path,const char*name,ipcbus_method_cb cb,void*userdata){
	return ipcbus_create_method_ex(bus,path,name,0,cb,userdata);
}

int ipcbus_create_method_ex(int bus,const char*path,const char*name,uint32_t flags,ipcbus_method_cb cb,void*userdata){
	if(!cb){
		errno=EINVAL;
		return -1;
	}
	return do_register(bus,path,name,REC_METHOD,flags,false,0,(void*)cb,userdata);
}

int ipcbus_create_method_mode(int bus,const char*path,const char*name,uint32_t mode,ipcbus_method_cb cb,void*userdata){
	return ipcbus_create_method_ex_mode(bus,path,name,0,mode,cb,userdata);
}

int ipcbus_create_method_ex_mode(int bus,const char*path,const char*name,uint32_t flags,uint32_t mode,ipcbus_method_cb cb,void*userdata){
	if(!cb||flags&IPCBUS_REG_MODE){
		errno=EINVAL;
		return -1;
	}
	return do_register(bus,path,name,REC_METHOD,flags,true,mode,(void*)cb,userdata);
}

int ipcbus_method_owns(int method){
	return ipcbus_sys_ctl(method,IPCBUS_CTL_METHOD_OWNER,NULL);
}

uint64_t ipcbus_bus_id(int bus){
	ipcbus_lib*lib=find_bus(bus);
	return lib?lib->id:0;
}

static int describe_payload(int handle,const payload*p){
	struct ipcbus_describe_args a={.data=(uintptr_t)p->data,.len=(uint32_t)p->len};
	return ipcbus_sys_ctl(handle,IPCBUS_CTL_DESCRIBE,&a)<0?-1:0;
}

int ipcbus_describe(int handle,const ipcbus_value*description){
	ipcbus_lib*lib;
	payload p;
	if(!find_rec(handle,&lib)||from_tree(lib,description,&p))return -1;
	return describe_payload(handle,&p);
}

int ipcbus_describe_writer(int handle,ipcbus_writer*w){
	payload p;
	if(from_writer(w,&p))return -1;
	return describe_payload(handle,&p);
}

// a Policy request: give the prefix to uid and gid, or take it back
static int policy_call(int bus,const char*prefix,bool remove,uid_t uid,int64_t gid){
	ipcbus_value*request=ipcbus_value_map();
	ipcbus_result res={0};
	int r;
	if(!request||!prefix||ipcbus_value_set(request,"prefix",ipcbus_value_string(prefix))||
		(remove?ipcbus_value_set(request,"remove",ipcbus_value_bool(true)):
		ipcbus_value_set(request,"uid",ipcbus_value_int(uid))||(gid>=0&&ipcbus_value_set(request,"gid",ipcbus_value_int(gid))))){
		ipcbus_value_free(request);
		errno=prefix?ENOMEM:EINVAL;
		return -1;
	}
	r=ipcbus_call_method(bus,"/kernel/ipcbus","Policy",request,&res);
	ipcbus_value_free(request);
	ipcbus_result_release(bus,&res);
	if(r<0)return -1;
	// the method's refusal, as an errno
	if(res.status<0){
		errno=-res.status;
		return -1;
	}
	return 0;
}

int ipcbus_set_policy(int bus,const char*prefix,uid_t uid,int64_t gid){
	return policy_call(bus,prefix,false,uid,gid);
}

int ipcbus_ensure_policy(int bus,const char*prefix,uid_t uid,int64_t gid){
	ipcbus_result res={0};
	size_t best=0;
	bool held=false;
	if(!prefix){errno=EINVAL;return -1;}
	if(ipcbus_call_method(bus,"/kernel/ipcbus","Policy",NULL,&res)>=0&&res.status>=0){
		// as the kernel does, the longest rule over the prefix decides
		for(size_t i=0,n=ipcbus_view_count(res.value);i<n;i++){
			ipcbus_view rule=ipcbus_view_at(res.value,i);
			const char*at=ipcbus_view_string(ipcbus_view_get(rule,"prefix"),NULL);
			int64_t owner=-1,group=-1;
			size_t len=at?strlen(at):0;
			if(len<=best||(len>1&&(strncmp(prefix,at,len)||(prefix[len]&&prefix[len]!='/'))))continue;
			(void)ipcbus_view_int(ipcbus_view_get(rule,"uid"),&owner);
			(void)ipcbus_view_int(ipcbus_view_get(rule,"gid"),&group);
			best=len;
			held=owner==(int64_t)uid&&group==gid;
		}
	}
	ipcbus_result_release(bus,&res);
	return held?0:ipcbus_set_policy(bus,prefix,uid,gid);
}

int ipcbus_reserve_path(int bus,const char*path,const char*unit,uint64_t*generation){
	struct ipcbus_path_reserve_args args={
		.path=(uint64_t)(uintptr_t)path,.unit=(uint64_t)(uintptr_t)unit,
	};
	int result=ipcbus_sys_ctl(bus,IPCBUS_CTL_PATH_RESERVE,&args);
	if(!result&&generation)*generation=args.generation;
	return result;
}

int ipcbus_release_path(int bus,const char*path,const char*unit,uint64_t generation){
	struct ipcbus_path_reserve_args args={.path=(uint64_t)(uintptr_t)path,
		.unit=(uint64_t)(uintptr_t)unit,.generation=generation};
	return ipcbus_sys_ctl(bus,IPCBUS_CTL_PATH_RELEASE,&args);
}

int ipcbus_bind_path(int bus,const char*path,int recipient,uint64_t lease_bus,uint64_t generation){
	struct ipcbus_path_bind_args args={.path=(uint64_t)(uintptr_t)path,.lease_bus=lease_bus,.recipient=recipient,.generation=generation};
	return ipcbus_sys_ctl(bus,IPCBUS_CTL_PATH_BIND,&args);
}

int ipcbus_remove_policy(int bus,const char*prefix){
	return policy_call(bus,prefix,true,0,-1);
}

int ipcbus_list(int bus,const char*prefix,ipcbus_result*result){
	ipcbus_value*request=ipcbus_value_map();
	int r;
	if(!request||(prefix&&ipcbus_value_set(request,"prefix",ipcbus_value_string(prefix)))){
		ipcbus_value_free(request);
		errno=ENOMEM;
		return -1;
	}
	r=ipcbus_call_method(bus,"/bus","List",request,result);
	ipcbus_value_free(request);
	return r;
}

static int send_payload(int channel,uint64_t to,const payload*p){
	struct ipcbus_send_args a={
		.data=(uintptr_t)p->data,
		.len=(uint32_t)p->len,
		.fds=(uintptr_t)p->fds,
		.nfds=p->nfds,
		.to=to,
	};
	return ipcbus_sys_send(channel,&a)<0?-1:0;
}

int ipcbus_send_channel_to(int channel,uint64_t bus,const ipcbus_value*event){
	ipcbus_lib*lib;
	payload p;
	if(!find_rec(channel,&lib))return -1;
	if(from_tree(lib,event,&p))return -1;
	return send_payload(channel,bus,&p);
}

int ipcbus_send_channel_to_writer(int channel,uint64_t bus,ipcbus_writer*w){
	payload p;
	if(from_writer(w,&p))return -1;
	return send_payload(channel,bus,&p);
}

int ipcbus_send_channel(int channel,const ipcbus_value*event){
	return ipcbus_send_channel_to(channel,0,event);
}

int ipcbus_send_channel_writer(int channel,ipcbus_writer*w){
	return ipcbus_send_channel_to_writer(channel,0,w);
}

/*
 * The answer dispatch makes for a callback that gave none, small and with
 * no descriptors, is copied aside and sent by the receive ipcbus_poll makes
 * next, saving a system call. One a callback gives goes at once: it may be
 * waited on by whoever the callback calls next.
 */
static bool fold_reply(const struct ipcbus_reply_args*a,int bus,bool secret){
	ipcbus_lib*lib;
	if(a->nfds||a->len>REPLY_FOLD_MAX)return false;
	if(!(lib=find_bus(bus))||!lib->folding||lib->reply_pending)return false;
	lib->reply=*a;
	lib->reply_secret=secret;
	if(a->len){
		memcpy(lib->reply_data,(const void*)(uintptr_t)a->data,a->len);
		lib->reply.data=(uintptr_t)lib->reply_data;
	}
	lib->reply_pending=true;
	return true;
}

static int reply_payload(ipcbus_call*call,int32_t status,const payload*p,uint32_t flags){
	struct ipcbus_reply_args a={
		.call_id=call->id,
		.data=(uintptr_t)p->data,
		.len=(uint32_t)p->len,
		.fds=(uintptr_t)p->fds,
		.nfds=p->nfds,
		.status=status,
		.flags=flags,
	};
	int r=0;
	if(call->noreply);
	else if(call->heap||!fold_reply(&a,call->bus,call->secret))r=ipcbus_sys_reply(call->bus,&a);
	call->answered=true;
	if(call->heap)free(call);
	return r<0?-1:0;
}

/*
 * The bus a call is answered on, NULL with errno set when it cannot be: one
 * kept whose bus is gone is let go of then, as nothing else ever would.
 */
static ipcbus_lib*call_bus(ipcbus_call*call){
	ipcbus_lib*lib;
	if(!call||call->answered){
		errno=EINVAL;
		return NULL;
	}
	if(!(lib=find_bus(call->bus))||lib->id!=call->bus_id){
		if(call->heap)free(call);
		errno=EBADF;
		return NULL;
	}
	return lib;
}

int ipcbus_reply(ipcbus_call*call,int32_t status,const ipcbus_value*answer){
	ipcbus_lib*lib;
	payload p;
	if(!(lib=call_bus(call)))return -1;
	if(from_tree(lib,answer,&p))return -1;
	return reply_payload(call,status,&p,0);
}

int ipcbus_call_authorized(ipcbus_call*call){
	if(!call_bus(call))return -1;
	return ipcbus_sys_ctl(call->bus,IPCBUS_CTL_CALL_AUTHORIZED,&call->id);
}

int ipcbus_call_subject_get(ipcbus_call*call,struct ipcbus_call_subject*subject){
	return ipcbus_call_subject_group(call,(gid_t)-1,subject);
}

int ipcbus_call_subject_group(ipcbus_call*call,gid_t gid,struct ipcbus_call_subject*subject){
	if(!subject){errno=EINVAL;return -1;}
	if(!call_bus(call))return -1;
	subject->call_id=call->id;
	subject->gid=gid;
	return ipcbus_sys_ctl(call->bus,IPCBUS_CTL_CALL_SUBJECT,subject);
}

int ipcbus_reply_writer(ipcbus_call*call,int32_t status,ipcbus_writer*w){
	payload p;
	if(!call_bus(call))return -1;
	if(from_writer(w,&p))return -1;
	return reply_payload(call,status,&p,0);
}

int ipcbus_reply_error(ipcbus_call*call,int32_t status,const char*name,const char*message){
	ipcbus_lib*lib;
	payload p;
	if(!name||!*name){
		errno=EINVAL;
		return -1;
	}
	if(!(lib=call_bus(call)))return -1;
	ipcbus_writer_reset(&lib->scratch);
	ipcbus_write_map_begin(&lib->scratch);
	ipcbus_write_key(&lib->scratch,"error");
	ipcbus_write_string(&lib->scratch,name);
	if(message){
		ipcbus_write_key(&lib->scratch,"message");
		ipcbus_write_string(&lib->scratch,message);
	}
	ipcbus_write_map_end(&lib->scratch);
	if(from_writer(&lib->scratch,&p))return -1;
	return reply_payload(call,status,&p,IPCBUS_REPLY_ERROR);
}

const char*ipcbus_error_name(ipcbus_view value,uint32_t flags,const char**message){
	const char*name;
	if(message)*message=NULL;
	if(!(flags&IPCBUS_MSGF_ERROR)||!(name=ipcbus_view_string(ipcbus_view_get(value,"error"),NULL)))return NULL;
	if(message)*message=ipcbus_view_string(ipcbus_view_get(value,"message"),NULL);
	return name;
}

ipcbus_call*ipcbus_defer(ipcbus_call*call){
	ipcbus_call*kept;
	if(!call||call->answered||call->heap){
		errno=EINVAL;
		return NULL;
	}
	if(!(kept=malloc(sizeof(*kept)))){
		errno=ENOMEM;
		return NULL;
	}
	*kept=*call;
	kept->heap=true;
	call->deferred=true;
	return kept;
}

uint64_t ipcbus_call_id(const ipcbus_call*call){
	return call?call->id:0;
}

int ipcbus_method_on_cancel(int method,ipcbus_event_cb callback){
	ipcbus_rec*rec=find_rec(method,NULL);
	if(!rec)return -1;
	if(rec->kind!=REC_METHOD){errno=EINVAL;return -1;}
	rec->cancel=callback;
	return 0;
}

/*
 * A sync call to a method this bus serves never returns: the thread that
 * would read the call is the one waiting, in dispatch or not. Only while
 * it has the name, though: one queued for it, or that lost it, calls
 * whoever has it.
 */
static bool calls_itself(ipcbus_lib*lib,const char*path,const char*name){
	for(ipcbus_rec*rec=lib->recs;rec;rec=rec->next)
		if(rec->kind==REC_METHOD&&!rec->dead&&!strcmp(rec->path,path)&&!strcmp(rec->name,name))
			return ipcbus_method_owns(rec->fd)!=0;
	return false;
}

static void fill_call(struct ipcbus_call_args*a,const char*path,const char*name,const payload*p){
	a->path=(uintptr_t)path;
	a->name=(uintptr_t)name;
	a->flags=IPCBUS_CLOEXEC;
	a->data=(uintptr_t)p->data;
	a->len=(uint32_t)p->len;
	a->fds=(uintptr_t)p->fds;
	a->nfds=p->nfds;
}

static int call_payload(ipcbus_lib*lib,const char*path,const char*name,const payload*p,ipcbus_result*res){
	struct ipcbus_call_args a={0};
	int r;
	res->value=(ipcbus_view){0};
	res->status=0;
	res->flags=0;
	res->handle=0;
	res->fds=(ipcbus_fdset){.fds=res->fd_numbers};
	if(path&&name&&calls_itself(lib,path,name)){
		errno=EDEADLK;
		return -1;
	}
	fill_call(&a,path,name,p);
	// a client that never polls still gives its answers' space back
	if(lib->nrelease&&!lib->dispatching)a.release=lib->release[--lib->nrelease];
	a.reply=(uintptr_t)res->space;
	a.reply_cap=sizeof(res->space);
	a.reply_fds=(uintptr_t)res->fd_numbers;
	a.reply_fds_cap=IPCBUS_MAX_FDS;
	a.timeout_ms=res->timeout_ms?(res->timeout_ms<0?0:res->timeout_ms):lib->timeout_ms;
	if((r=ipcbus_sys_call(lib->fd,&a))<0)return -1;
	res->status=a.status;
	res->flags=a.reply_flags;
	res->fds.count=a.reply_nfds;
	if(a.reply_off!=IPCBUS_OFF_NONE){
		struct ipcbus_msg_hdr hdr;
		if(!read_header(lib,a.reply_off,&hdr)){
			close_untaken(&res->fds);
			res->fds.count=0;
			res->status=0;
			res->flags=0;
			queue_release(lib,a.reply_handle);
			errno=EACCES;
			return -1;
		}
		res->value=ipcbus_view_root(lib->pool+a.reply_off+hdr.payload_off,hdr.payload_len,&res->fds);
		res->handle=a.reply_handle;
	}else res->value=ipcbus_view_root(res->space,a.reply_len,&res->fds);
	return 0;
}

static int call_oneway(ipcbus_lib*lib,const char*path,const char*name,const payload*p){
	struct ipcbus_call_args a={0};
	fill_call(&a,path,name,p);
	a.flags|=IPCBUS_CALL_NOREPLY;
	return ipcbus_sys_call(lib->fd,&a)<0?-1:0;
}

int ipcbus_call_method_oneway(int bus,const char*path,const char*name,const ipcbus_value*args){
	ipcbus_lib*lib=find_bus(bus);
	payload p;
	if(!lib||from_tree(lib,args,&p))return -1;
	return call_oneway(lib,path,name,&p);
}

int ipcbus_call_method_oneway_writer(int bus,const char*path,const char*name,ipcbus_writer*w){
	ipcbus_lib*lib=find_bus(bus);
	payload p;
	if(!lib||from_writer(w,&p))return -1;
	return call_oneway(lib,path,name,&p);
}

int ipcbus_call_method(int bus,const char*path,const char*name,const ipcbus_value*args,ipcbus_result*result){
	ipcbus_result none={0};
	ipcbus_lib*lib=find_bus(bus);
	payload p;
	int r;
	if(!lib||from_tree(lib,args,&p))return -1;
	r=call_payload(lib,path,name,&p,result?:&none);
	if(!result)ipcbus_result_release(bus,&none);
	return r;
}

int ipcbus_call_method_writer(int bus,const char*path,const char*name,ipcbus_writer*w,ipcbus_result*result){
	ipcbus_result none={0};
	ipcbus_lib*lib=find_bus(bus);
	payload p;
	int r;
	if(!lib||from_writer(w,&p))return -1;
	r=call_payload(lib,path,name,&p,result?:&none);
	if(!result)ipcbus_result_release(bus,&none);
	return r;
}

void ipcbus_result_release(int bus,ipcbus_result*result){
	ipcbus_lib*lib=find_bus(bus);
	if(!result)return;
	close_untaken(&result->fds);
	result->fds.count=0;
	if(lib&&result->handle)queue_release(lib,result->handle);
	result->handle=0;
	result->value=(ipcbus_view){0};
	if(result->flags&IPCBUS_MSGF_SECRET)explicit_bzero(result->space,sizeof(result->space));
}

static int call_async_payload(ipcbus_lib*lib,const char*path,const char*name,const payload*p,
	int timeout_ms,ipcbus_done_cb cb,void*userdata
){
	struct ipcbus_call_args a={0};
	ipcbus_rec*rec;
	int fd;
	if(!cb){
		errno=EINVAL;
		return -1;
	}
	if(!(rec=new_rec(lib,REC_ASYNC,userdata))){
		errno=ENOMEM;
		return -1;
	}
	rec->cb.done=cb;
	if(timeout_ms>0)rec->deadline=now_ms()+(uint64_t)timeout_ms;
	fill_call(&a,path,name,p);
	a.cookie=rec->cookie;
	if((fd=rec_handle(rec,ipcbus_sys_call_async(lib->fd,&a)))>=0&&rec->deadline)time_rec(rec);
	return fd;
}

int ipcbus_call_method_async(int bus,const char*path,const char*name,
	const ipcbus_value*args,int timeout_ms,ipcbus_done_cb cb,void*userdata
){
	ipcbus_lib*lib=find_bus(bus);
	payload p;
	if(!lib||from_tree(lib,args,&p))return -1;
	return call_async_payload(lib,path,name,&p,timeout_ms?timeout_ms:lib->timeout_ms,cb,userdata);
}

int ipcbus_call_method_async_writer(int bus,const char*path,const char*name,
	ipcbus_writer*w,int timeout_ms,ipcbus_done_cb cb,void*userdata
){
	ipcbus_lib*lib=find_bus(bus);
	payload p;
	if(!lib||from_writer(w,&p))return -1;
	return call_async_payload(lib,path,name,&p,timeout_ms?timeout_ms:lib->timeout_ms,cb,userdata);
}

static int create_property(ipcbus_lib*lib,const char*path,const char*name,uint32_t flags,const payload*p,ipcbus_property_cb cb,void*userdata){
	struct ipcbus_property_args a={
		.path=(uintptr_t)path,
		.name=(uintptr_t)name,
		.data=(uintptr_t)p->data,
		.len=(uint32_t)p->len,
		.flags=flags|IPCBUS_CLOEXEC,
	};
	ipcbus_rec*rec;
	object_mode(lib,&a.flags,&a.mode);
	if(!(rec=new_rec(lib,REC_PROPERTY,userdata))){
		errno=ENOMEM;
		return -1;
	}
	rec->cb.property=cb;
	a.cookie=rec->cookie;
	return rec_handle(rec,ipcbus_sys_property(lib->fd,&a));
}

int ipcbus_create_property(int bus,const char*path,const char*name,uint32_t flags,const ipcbus_value*value,ipcbus_property_cb cb,void*userdata){
	ipcbus_lib*lib=find_bus(bus);
	payload p;
	if(!lib||from_tree(lib,value,&p))return -1;
	return create_property(lib,path,name,flags,&p,cb,userdata);
}

int ipcbus_create_property_writer(int bus,const char*path,const char*name,uint32_t flags,ipcbus_writer*w,ipcbus_property_cb cb,void*userdata){
	ipcbus_lib*lib=find_bus(bus);
	payload p;
	if(!lib||from_writer(w,&p))return -1;
	return create_property(lib,path,name,flags,&p,cb,userdata);
}

// a write through fd: the property itself, or a bus and the name
static int write_payload(int fd,const char*path,const char*name,const payload*p,int timeout_ms){
	struct ipcbus_prop_args a={
		.path=(uintptr_t)path,
		.name=(uintptr_t)name,
		.data=(uintptr_t)p->data,
		.len=(uint32_t)p->len,
		.timeout_ms=timeout_ms,
	};
	return ipcbus_sys_property_set(fd,&a)<0?-1:0;
}

int ipcbus_property_set(int prop,const ipcbus_value*value){
	ipcbus_lib*lib;
	payload p;
	if(!find_rec(prop,&lib)||from_tree(lib,value,&p))return -1;
	return write_payload(prop,NULL,NULL,&p,0);
}

int ipcbus_property_set_writer(int prop,ipcbus_writer*w){
	payload p;
	if(from_writer(w,&p))return -1;
	return write_payload(prop,NULL,NULL,&p,0);
}

int ipcbus_property_set_view(int prop,ipcbus_view value){
	ipcbus_lib*lib;
	payload p={0};
	if(!find_rec(prop,&lib))return -1;
	// an invalid view is the empty message, a NULL value
	if(value.at){
		ipcbus_writer_reset(&lib->scratch);
		ipcbus_write_view(&lib->scratch,value);
		if(from_writer(&lib->scratch,&p))return -1;
	}
	return write_payload(prop,NULL,NULL,&p,0);
}

int ipcbus_property_set_many(const int*props,const ipcbus_value*const*values,size_t n){
	struct ipcbus_prop_item items[IPCBUS_PROP_MANY_MAX];
	struct ipcbus_prop_many_args a={.items=(uintptr_t)items,.count=(uint32_t)n};
	ipcbus_writer*w;
	int r=0,err;
	if(!props||!values||!n||n>IPCBUS_PROP_MANY_MAX){
		errno=EINVAL;
		return -1;
	}
	// each value has a buffer of its own until they all go
	if(!(w=calloc(n,sizeof(*w)))){
		errno=ENOMEM;
		return -1;
	}
	for(size_t i=0;i<n;i++){
		const void*data=NULL;
		size_t len=0;
		ipcbus_writer_init(&w[i],NULL,0);
		if(values[i]){
			ipcbus_value_write(values[i],&w[i]);
			if(!r&&(r=ipcbus_writer_finish(&w[i],&data,&len)))errno=r;
		}
		items[i]=(struct ipcbus_prop_item){.data=(uintptr_t)data,.len=(uint32_t)len,.prop=props[i]};
	}
	r=r?-1:ipcbus_sys_property_set_many(&a);
	err=errno;
	for(size_t i=0;i<n;i++)ipcbus_writer_fini(&w[i]);
	free(w);
	errno=err;
	return r<0?-1:0;
}

int ipcbus_read_properties(int bus,const char*path,ipcbus_result*result){
	ipcbus_value*request=ipcbus_value_map();
	int r;
	if(!request||ipcbus_value_set(request,"path",ipcbus_value_string(path?path:""))){
		ipcbus_value_free(request);
		errno=ENOMEM;
		return -1;
	}
	r=ipcbus_call_method(bus,"/bus","Properties",request,result);
	ipcbus_value_free(request);
	return r;
}

int ipcbus_property_set_flags(int prop,uint32_t flags){
	return ipcbus_sys_ctl(prop,IPCBUS_CTL_PROPERTY_FLAGS,&flags)<0?-1:0;
}

int ipcbus_property_set_reader(int prop,uint64_t bus,int pidfd,pid_t tgid){
	struct ipcbus_property_reader_args args={.bus=bus,.pidfd=pidfd,.tgid=tgid};
	return ipcbus_sys_ctl(prop,IPCBUS_CTL_PROPERTY_READER,&args)<0?-1:0;
}

int ipcbus_read_property_into(int bus,const char*path,const char*name,void*data,size_t capacity,ipcbus_view*value){
	ipcbus_lib*lib=find_bus(bus);
	struct ipcbus_prop_args args={
		.path=(uintptr_t)path,.name=(uintptr_t)name,.data=(uintptr_t)data,
	};
	if(!lib)return -1;
	if(!data||!value||capacity>UINT32_MAX){errno=EINVAL;return -1;}
	*value=(ipcbus_view){0};
	args.len=(uint32_t)capacity;
	if(ipcbus_sys_property_get(bus,&args)<0)return -1;
	if(args.off!=IPCBUS_OFF_NONE){
		queue_release(lib,args.handle);
		errno=EMSGSIZE;
		return -1;
	}
	*value=ipcbus_view_root(data,args.value_len,NULL);
	return 0;
}

int ipcbus_read_property(int bus,const char*path,const char*name,ipcbus_result*result){
	ipcbus_lib*lib=find_bus(bus);
	struct ipcbus_prop_args a={
		.path=(uintptr_t)path,
		.name=(uintptr_t)name,
	};
	if(!lib)return -1;
	if(!result){
		errno=EINVAL;
		return -1;
	}
	result->value=(ipcbus_view){0};
	result->status=0;
	result->flags=0;
	result->handle=0;
	result->fds=(ipcbus_fdset){.fds=result->fd_numbers};
	a.data=(uintptr_t)result->space;
	a.len=sizeof(result->space);
	if(lib->nrelease&&!lib->dispatching)a.release=lib->release[--lib->nrelease];
	if(ipcbus_sys_property_get(bus,&a)<0)return -1;
	result->version=a.version;
	result->pid=a.pid;
	if(a.off!=IPCBUS_OFF_NONE){
		struct ipcbus_msg_hdr hdr;
		if(!read_header(lib,a.off,&hdr)){
			queue_release(lib,a.handle);
			errno=EACCES;
			return -1;
		}
		result->value=ipcbus_view_root(lib->pool+a.off+hdr.payload_off,hdr.payload_len,&result->fds);
		result->handle=a.handle;
	}else result->value=ipcbus_view_root(result->space,a.value_len,&result->fds);
	return 0;
}

int ipcbus_write_property(int bus,const char*path,const char*name,const ipcbus_value*value){
	ipcbus_lib*lib=find_bus(bus);
	payload p;
	if(!lib||from_tree(lib,value,&p))return -1;
	return write_payload(bus,path,name,&p,lib->timeout_ms);
}

int ipcbus_write_property_writer(int bus,const char*path,const char*name,ipcbus_writer*w){
	ipcbus_lib*lib=find_bus(bus);
	payload p;
	if(!lib||from_writer(w,&p))return -1;
	return write_payload(bus,path,name,&p,lib->timeout_ms);
}

// a record's message: its value and descriptors, read in place, after h, a checked copy of its header
static void message_of(ipcbus_lib*lib,const struct ipcbus_recv_ent*ent,const struct ipcbus_msg_hdr*h,
	ipcbus_message*msg,ipcbus_fdset*fds
){
	const uint8_t*at;
	memset(msg,0,sizeof(*msg));
	*fds=(ipcbus_fdset){0};
	msg->type=ent->type;
	if(ent->type==IPCBUS_MSG_LOST)msg->lost=(uint64_t)ent->arg;
	if(ent->off==IPCBUS_OFF_NONE){
		if(ent->type==IPCBUS_MSG_REPLY)msg->error=(int)-ent->arg;
		if(ent->type==IPCBUS_MSG_CANCEL)msg->call_id=(uint64_t)ent->arg;
		return;
	}
	at=lib->pool+ent->off;
	fds->fds=(const int32_t*)(at+h->fds_off);
	fds->count=h->nfds;
	msg->value=ipcbus_view_root(at+h->payload_off,h->payload_len,fds);
	msg->pid=h->pid;
	msg->tgid=h->tgid;
	msg->sid=h->sid;
	msg->seq=h->seq;
	msg->status=h->status;
	msg->bus=h->bus;
	msg->uid=h->uid;
	msg->gid=h->gid;
	msg->ruid=h->ruid;
	msg->ngroups=h->ngroups;
	memcpy(msg->groups,h->groups,sizeof(msg->groups));
	msg->role=h->role;
	msg->role_unit=h->role==AUX_ROLE_SERVICE?((const struct ipcbus_msg_hdr*)at)->role_unit:NULL;
	msg->caps=h->caps;
	msg->handle=ent->handle;
	msg->identity = h->identity;
	msg->receiver_bus = lib->id;
	msg->flags=h->flags;
	msg->call_id=h->call_id;
	if(h->name_len){
		msg->path=(const char*)at+h->name_off;
		msg->name=msg->path+strlen(msg->path)+1;
		msg->kind=h->kind;
	}
}

// the answer dispatch makes itself, which may wait for the next receive
static void auto_reply(ipcbus_lib*lib,ipcbus_call*call,int32_t status){
	lib->folding=true;
	(void)ipcbus_reply(call,status,NULL);
	lib->folding=false;
}

/*
 * After an EACCES: whether our ids no longer cover the bus, as the kernel maps
 * the pool under the check it receives by. An answer may be refused for itself.
 */
static bool bus_refused(ipcbus_lib*lib){
	return refresh_pool(lib)<0&&errno==EACCES;
}

// a folded answer goes before the next message, whose callback may wait on its caller
static void flush_reply(ipcbus_lib*lib){
	if(!lib->reply_pending)return;
	// one refused with the bus waits for our ids to cover it again
	if(ipcbus_sys_reply(lib->fd,&lib->reply)<0&&errno==EACCES&&bus_refused(lib))return;
	lib->reply_pending=false;
	if(lib->reply_secret)explicit_bzero(lib->reply_data,sizeof(lib->reply_data));
	lib->reply_secret=false;
}

/*
 * Nothing in it can be trusted, the sender least: no callback sees it. Only
 * an asynchronous call, named by the entry itself, is told that it failed.
 */
static void refuse(ipcbus_lib*lib,const struct ipcbus_recv_ent*ent,ipcbus_rec*rec){
	ipcbus_message msg={.type=IPCBUS_MSG_REPLY,.error=EACCES};
	queue_release(lib,ent->handle);
	if(ent->type!=IPCBUS_MSG_REPLY||!rec||rec->dead||rec->kind!=REC_ASYNC)return;
	kill_rec(rec);
	close(rec->fd);
	rec->cb.done(lib->fd,rec->fd,&msg,rec->userdata);
}

/*
 * A receive refused because our ids no longer cover what the bus was opened
 * with brings no answer ever: every asynchronous call waiting for one fails,
 * a poll's worth at a time.
 */
static int refuse_waiting(ipcbus_lib*lib){
	ipcbus_message msg={.type=IPCBUS_MSG_REPLY,.error=EACCES};
	int count=0;
	lib->dispatching++;
	for(ipcbus_rec*rec=lib->recs;rec&&count<RECV_BATCH;rec=rec->next)if(rec->kind==REC_ASYNC&&!rec->dead&&rec->fd>=0){
		kill_rec(rec);
		close(rec->fd);
		rec->cb.done(lib->fd,rec->fd,&msg,rec->userdata);
		count++;
	}
	lib->dispatching--;
	sweep(lib);
	return count;
}

static void dispatch(ipcbus_lib*lib,const struct ipcbus_recv_ent*ent){
	ipcbus_rec*rec=rec_of_cookie(lib,ent->cookie);
	struct ipcbus_msg_hdr hdr;
	ipcbus_message msg;
	ipcbus_fdset fds;
	flush_reply(lib);
	if(ent->off!=IPCBUS_OFF_NONE&&!read_header(lib,ent->off,&hdr)){
		refuse(lib,ent,rec);
		return;
	}
	message_of(lib,ent,&hdr,&msg,&fds);
	// a monitor's copy of a call or answer is only looked at
	if(msg.flags&IPCBUS_MSGF_MONITOR){
		if(rec&&!rec->dead&&rec->kind==REC_SUB)rec->cb.event(lib->fd,rec->fd,&msg,rec->userdata);
		close_untaken(&fds);
		if(ent->off!=IPCBUS_OFF_NONE)queue_release(lib,ent->handle);
		return;
	}
	switch(ent->type){
		case IPCBUS_MSG_CANCEL:
			if(rec&&!rec->dead&&rec->kind==REC_METHOD&&rec->cancel)
				rec->cancel(lib->fd,rec->fd,&msg,rec->userdata);
		break;
		case IPCBUS_MSG_CALL:{
			ipcbus_call call={.bus=lib->fd,.bus_id=lib->id,.id=msg.call_id,
				.secret=(msg.flags&IPCBUS_MSGF_SECRET)!=0,.noreply=(msg.flags&IPCBUS_MSGF_NOREPLY)!=0};
			int32_t status;
			if(!rec||rec->dead||rec->kind!=REC_METHOD){
				auto_reply(lib,&call,-ENOENT);
				break;
			}
			status=rec->cb.method(lib->fd,&call,&msg,rec->userdata);
			if(!call.answered&&!call.deferred)auto_reply(lib,&call,status);
		}break;
		case IPCBUS_MSG_NAME_ACQUIRED:
		case IPCBUS_MSG_NAME_LOST:
			// a method that shares its name hears of it with no call
			if(rec&&!rec->dead&&rec->kind==REC_METHOD)(void)rec->cb.method(lib->fd,NULL,&msg,rec->userdata);
		break;
		case IPCBUS_MSG_SET:{
			ipcbus_call call={.bus=lib->fd,.bus_id=lib->id,.id=msg.call_id};
			int32_t status=0;
			if(!rec||rec->dead||rec->kind!=REC_PROPERTY){
				auto_reply(lib,&call,-ENOENT);
				break;
			}
			if(rec->cb.property)status=rec->cb.property(lib->fd,rec->fd,&call,&msg,rec->userdata);
			if(call.answered||call.deferred)break;
			// closed by its own review: its number may be another's by now, and the write has nowhere to go
			if(rec->dead){
				auto_reply(lib,&call,-ENOENT);
				break;
			}
			// taken as it is: written before the writer hears it was
			if(!status&&ipcbus_property_set_view(rec->fd,msg.value)<0)status=-errno;
			auto_reply(lib,&call,status);
		}break;
		case IPCBUS_MSG_REPLY:
			if(!rec||rec->dead||rec->kind!=REC_ASYNC)break;
			// done before the callback, which may want its descriptor number back
			kill_rec(rec);
			close(rec->fd);
			rec->cb.done(lib->fd,rec->fd,&msg,rec->userdata);
		break;
		default:
			if(!rec||rec->dead)break;
			if(rec->kind==REC_DEATH){death_dispatch(lib,rec,&msg);break;}
			// what someone else wrote to a property of ours
			if(rec->kind==REC_PROPERTY){
				if(rec->cb.property)(void)rec->cb.property(lib->fd,rec->fd,NULL,&msg,rec->userdata);
				break;
			}
			if(rec->kind!=REC_SUB)break;
			rec->cb.event(lib->fd,rec->fd,&msg,rec->userdata);
		break;
	}
	close_untaken(&fds);
	if(ent->off!=IPCBUS_OFF_NONE)queue_release(lib,ent->handle);
}

// asynchronous calls past their time fail here, the kernel keeps no timers
static int expire(ipcbus_lib*lib,unsigned budget){
	uint64_t now=now_ms();
	int count=0;
	ipcbus_rec*rec;
	while((unsigned)count<budget&&(rec=lib->timed)&&rec->deadline<=now){
		ipcbus_message msg={.type=IPCBUS_MSG_REPLY,.error=ETIMEDOUT};
		kill_rec(rec);
		close(rec->fd);
		rec->cb.done(lib->fd,rec->fd,&msg,rec->userdata);
		count++;
	}
	return count;
}

/*
 * One receive, carrying the pool space given back since the last one and
 * the answer dispatch left waiting. The answer goes before anything is
 * received; it is tried again only when our ids did not cover the bus.
 */
static int recv_batch(ipcbus_lib*lib,struct ipcbus_recv_ent*ents,int timeout_ms,unsigned capacity){
	struct ipcbus_recv_args a={
		.ents=(uintptr_t)ents,
		.ents_cap=capacity,
		.timeout_ms=timeout_ms,
		.flags=IPCBUS_CLOEXEC,
	};
	int n,err;
	if(lib->nrelease<=IPCBUS_RELEASE_INLINE){
		memcpy(a.release_inline,lib->release,lib->nrelease*sizeof(lib->release[0]));
		a.nrelease_inline=lib->nrelease;
	}else{
		a.release=(uintptr_t)lib->release;
		a.nrelease=lib->nrelease;
	}
	if(lib->reply_pending){
		a.flags|=IPCBUS_RECV_REPLY;
		a.reply=lib->reply;
	}
	n=ipcbus_sys_recv(lib->fd,&a);
	err=errno;
	/*
	 * The kernel takes the releases back, all it can of them, unless it
	 * failed before it got to them: a bad bus, or arguments it could not read.
	 */
	if(n>=0||(err!=EBADF&&err!=EFAULT&&err!=ENOMEM))lib->nrelease=0;
	if(n>=0||err!=EACCES||!bus_refused(lib))lib->reply_pending=false;
	errno=err;
	return n;
}

int ipcbus_timeout(int bus){
	ipcbus_lib*lib=find_bus(bus);
	uint64_t now;
	if(!lib||!lib->timed)return -1;
	now=now_ms();
	if(lib->timed->deadline<=now)return 0;
	return lib->timed->deadline-now>INT32_MAX?INT32_MAX:(int)(lib->timed->deadline-now);
}

int ipcbus_poll(int bus,int timeout_ms){
	struct ipcbus_recv_ent ents[RECV_BATCH];
	ipcbus_lib*lib=find_bus(bus);
	uint64_t now;
	int n,count=0;
	if(!lib)return -1;
	unsigned budget=RECV_BATCH;
	unsigned capacity=budget<RECV_BATCH?budget:RECV_BATCH;
	// wake for the next asynchronous call to run out of time
	if(lib->timed){
		int64_t left;
		now=now_ms();
		left=lib->timed->deadline>now?(int64_t)(lib->timed->deadline-now):0;
		if(timeout_ms<0||left<timeout_ms)timeout_ms=(int)left;
	}
	if((n=recv_batch(lib,ents,timeout_ms,capacity))<0&&errno!=EAGAIN){
		int err=errno;
		if(err==EACCES&&bus_refused(lib)&&(count=refuse_waiting(lib)))return count;
		errno=err;
		return -1;
	}
	lib->dispatching++;
	for(;;){
		for(int i=0;i<n;i++,count++)dispatch(lib,&ents[i]);
		if((unsigned)count==budget){flush_reply(lib);break;}
		capacity=budget-(unsigned)count;
		if(capacity>RECV_BATCH)capacity=RECV_BATCH;
		// an answer made while dispatching goes now, with whatever came meanwhile
		if(!lib->reply_pending||(n=recv_batch(lib,ents,0,capacity))<=0)break;
	}
	count+=expire(lib,budget-(unsigned)count);
	lib->dispatching--;
	sweep(lib);
	return count;
}

int ipcbus_shm_create(const char*name,size_t size,void**addr){
	void*map;
	int fd,err;
	if(!size||!addr){
		errno=EINVAL;
		return -1;
	}
	if((fd=memfd_create(name?name:"ipcbus-shm",MFD_CLOEXEC|MFD_ALLOW_SEALING))<0)return -1;
	// its size for good, as an SHM value takes only a memfd that cannot shrink under its receivers
	if(ftruncate(fd,(off_t)size)<0||fcntl(fd,F_ADD_SEALS,F_SEAL_SHRINK|F_SEAL_GROW|F_SEAL_SEAL)<0)goto fail;
	if((map=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0))==MAP_FAILED)goto fail;
	*addr=map;
	return fd;
	fail:
	err=errno;
	close(fd);
	errno=err;
	return -1;
}

/*
 * The receiver's descriptor maps the pages around the window from offset
 * 0, and ref->offset is where the window starts in them.
 */
int ipcbus_shm_map(const ipcbus_shm_ref*ref,bool writable,void**addr){
	void*map;
	if(!ref||!addr||ref->fd<0||(writable&&!ref->writable)){
		errno=ref&&ref->fd>=0?EACCES:EINVAL;
		return -1;
	}
	map=mmap(NULL,(size_t)(ref->offset+ref->size),PROT_READ|(writable?PROT_WRITE:0),MAP_SHARED,ref->fd,0);
	if(map==MAP_FAILED)return -1;
	*addr=(uint8_t*)map+ref->offset;
	return 0;
}

int ipcbus_shm_unmap(const ipcbus_shm_ref*ref,void*addr){
	if(!ref||!addr){
		errno=EINVAL;
		return -1;
	}
	return munmap((uint8_t*)addr-ref->offset,(size_t)(ref->offset+ref->size));
}
