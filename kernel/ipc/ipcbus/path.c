// SPDX-License-Identifier: LGPL-3.0-or-later
#include"ipcbus-private.h"
#include<kernel/security/commoncap.h>

static list_queue connections=list_queue_initiator;
static uint64_t last_generation;
mutex ipcbus_publication_lock=mutex_initiator("ipcbus-publication");
#ifdef CONFIG_FULL_SELFTEST
void(*ipcbus_path_revoke_test_hook)(void);
void(*ipcbus_path_disconnect_test_hook)(ipcbus_conn*);
int(*ipcbus_path_bind_test_hook)(ipcbus_conn*);
#endif

static bool covered_by(ipcbus_entry*entry,ipcbus_entry*root){
	bool covered=false;
	spinlock_lock(&ipcbus_ns_lock);
	for(ipcbus_entry*dir=entry->dir;dir;dir=dir->dir)if(dir->security){
		covered=dir==root;
		break;
	}
	spinlock_unlock(&ipcbus_ns_lock);
	return covered;
}

static void evict_entries(ipcbus_entry*root,list_queue*methods,list_queue*properties){
	char path[IPCBUS_PATH_MAX],name[IPCBUS_NAME_MAX];
	const char*after=NULL;
	uint8_t kind=0;
	ipcbus_entry*entry;
	bool more;
	while(ipcbus_entry_page(root->key,after,after?name:NULL,kind,&entry,1,&more)){
		strlcpy(path,entry->key,sizeof(path));
		strlcpy(name,entry->name,sizeof(name));
		kind=entry->kind;
		after=path;
		if(covered_by(entry,root)){
			(void)mutex_lock_uninterruptible(&entry->wlock);
			spinlock_lock(&entry->lock);
			bool live=entry->ch||entry->m||entry->prop;
			ipcbus_method_evict_locked(entry,methods);
			entry->ch=NULL;
			if(entry->prop){
				ipcbus_property*prop=ipcbus_property_get(entry->prop);
				list_queue_push(properties,&prop->revoke_node);
				if(prop->review){
					ipcbus_method*review=ipcbus_method_get(prop->review);
					list_queue_push(methods,&review->revoke_node);
				}
			}
			if(live)ipcbus_entry_changed_locked(entry,false);
			entry->prop=NULL;
			spinlock_unlock(&entry->lock);
			mutex_unlock(&entry->wlock);
		}
		ipcbus_entry_put(entry);
	}
}

static void revoke_entries(list_queue*methods,list_queue*properties){
	list*node;
	while((node=list_queue_pop(methods))){
		ipcbus_method*method=container_of(node,ipcbus_method,revoke_node);
		ipcbus_method_revoke(method);
		ipcbus_method_put(method);
	}
	while((node=list_queue_pop(properties))){
		ipcbus_property*prop=container_of(node,ipcbus_property,revoke_node);
		if(prop->orphaned)ipcbus_property_put(prop);
		ipcbus_property_put(prop);
	}
}

void ipcbus_path_register(ipcbus_conn*connection){
	spinlock_lock(&ipcbus_ns_lock);
	list_queue_push(&connections,&connection->registry_node);
	connection->registered=true;
	spinlock_unlock(&ipcbus_ns_lock);
}

void ipcbus_path_unregister(ipcbus_conn*connection){
	spinlock_lock(&ipcbus_ns_lock);
	if(connection->registered){
		list_queue_remove(&connections,&connection->registry_node);
		connection->registered=false;
	}
	spinlock_unlock(&ipcbus_ns_lock);
}

static ipcbus_conn*find_connection(uint64_t id){
	for(list*node=connections.head;node;node=list_next(node)){
		ipcbus_conn*connection=container_of(node,ipcbus_conn,registry_node);
		if(connection->id==id&&!__atomic_load_n(&connection->closed,__ATOMIC_ACQUIRE))return connection;
	}
	return NULL;
}

static bool manager_role(void){
	task*caller=task_current();
	return caller&&caller->aux_role==AUX_ROLE_MANAGER;
}

int ipcbus_path_reserve(ipcbus_conn*manager,const char*path,const char*unit,uint64_t*generation){
	ipcbus_entry*entry;
	ipcbus_path_security*fresh;
	list_queue methods=list_queue_initiator,properties=list_queue_initiator;
	bool evict=false;
	int result;
	if(!manager_role())return EPERM;
	if(!unit||!*unit||strchr(unit,'/')||strstr(unit,".."))return EINVAL;
	if(strlen(unit)>=sizeof(fresh->unit))return ENAMETOOLONG;
	if((result=ipcbus_check_path(path)))return result;
	if(!strcmp(path,"/")||!strcmp(path,"/kernel")||!strncmp(path,"/kernel/",8))return EACCES;
	if(!(fresh=zalloc(sizeof(*fresh))))return ENOMEM;
	strlcpy(fresh->unit,unit,sizeof(fresh->unit));
	if((result=ipcbus_entry_get(IPCBUS_KIND_PATH,path,"",true,&entry))){
		free(fresh);
		return result;
	}
	(void)mutex_lock_uninterruptible(&ipcbus_publication_lock);
	spinlock_lock(&ipcbus_ns_lock);
	if(__atomic_load_n(&manager->closed,__ATOMIC_ACQUIRE))result=ECONNRESET;
	else if(entry->security){
		if(entry->security->manager!=manager||strcmp(entry->security->unit,unit))result=EEXIST;
		else if(entry->security->revoking)result=ECONNRESET;
		else evict=!entry->security->owner_edge.ref;
	}else if(last_generation==UINT64_MAX)result=EOVERFLOW;
	else{
		fresh->generation=++last_generation;
		fresh->entry=entry;
		fresh->manager=ipcbus_conn_get(manager);
		list_queue_push(&manager->reservations,&fresh->manager_node);
		entry->security=fresh;
		fresh=NULL;
		evict=true;
		__atomic_add_fetch(&entry->refs,1,__ATOMIC_RELAXED);
	}
	if(!result&&generation)*generation=entry->security->generation;
	spinlock_unlock(&ipcbus_ns_lock);
	if(evict)evict_entries(entry,&methods,&properties);
	mutex_unlock(&ipcbus_publication_lock);
	revoke_entries(&methods,&properties);
	ipcbus_entry_put(entry);
	free(fresh);
	return result;
}

int ipcbus_path_bind(ipcbus_conn*manager,ipcbus_conn*recipient,const char*path,uint64_t lease_bus,uint64_t generation){
	ipcbus_entry*entry;
	ipcbus_conn*lease;
	int result;
	if(!manager_role())return EPERM;
	if(!manager||!recipient||!path)return EINVAL;
	if((result=ipcbus_entry_get(IPCBUS_KIND_PATH,path,"",false,&entry)))return result;
	spinlock_lock(&ipcbus_ns_lock);
	ipcbus_path_security*security=entry->security;
	if(!security)result=ENOENT;
	else if(security->manager!=manager)result=EPERM;
	else if(security->generation!=generation)result=ESTALE;
	else if(security->revoking)result=ECONNRESET;
	else if((security->complete||security->owner_edge.ref||security->lease_edge.ref)&&
		!ipcbus_path_is_bound(security))
		result=ECONNRESET;
	else if(__atomic_load_n(&recipient->closed,__ATOMIC_ACQUIRE))result=ECONNRESET;
	else if(!(lease=find_connection(lease_bus)))result=ECONNRESET;
	else if(lease==recipient)result=EINVAL;
	else if(security->owner_edge.ref)result=EBUSY;
	else if(recipient->anchors.head&&recipient->lease_bus!=lease_bus)result=EINVAL;
	else if(last_generation==UINT64_MAX)result=EOVERFLOW;
	else{
#ifdef CONFIG_FULL_SELFTEST
		int(*bind_test_hook)(ipcbus_conn*)=ipcbus_path_bind_test_hook;
		assert(spinlock_locked(&ipcbus_ns_lock));
		if(bind_test_hook&&(result=bind_test_hook(recipient))){
			spinlock_unlock(&ipcbus_ns_lock);
			ipcbus_entry_put(entry);
			return result;
		}
#endif
		__atomic_store_n(&recipient->lease_bus,lease_bus,__ATOMIC_RELEASE);
		spinlock_lock(&recipient->lock);
		recipient->ceiling_pending=true;
		spinlock_unlock(&recipient->lock);
		security->owner_edge.ref=ipcbus_conn_get(recipient);
		security->lease_edge.ref=ipcbus_conn_get(lease);
		security->generation=++last_generation;
		security->owner_generation=security->generation;
		list_queue_push(&recipient->anchors,&security->owner_edge.node);
		list_queue_push(&lease->leases,&security->lease_edge.node);
		security->complete=true;
	}
	spinlock_unlock(&ipcbus_ns_lock);
	ipcbus_entry_put(entry);
	return result;
}

static void detach_owner(ipcbus_path_security*security,ipcbus_conn*found,
	bool lease_side,ipcbus_conn**owner,ipcbus_conn**lease){
	ipcbus_conn*old_owner=security->owner_edge.ref;
	ipcbus_conn*old_lease=security->lease_edge.ref;
	*owner=old_owner;
	*lease=old_lease;
	if(found&&lease_side)list_queue_remove(&found->leases,&security->lease_edge.node);
	else if(found)list_queue_remove(&found->anchors,&security->owner_edge.node);
	if(!found||lease_side){
		if(old_owner)list_queue_remove(&old_owner->anchors,&security->owner_edge.node);
	}
	if(!found||!lease_side){
		if(old_lease)list_queue_remove(&old_lease->leases,&security->lease_edge.node);
	}
	if(old_owner&&!old_owner->anchors.head)__atomic_store_n(&old_owner->lease_bus,0,__ATOMIC_RELEASE);
	security->complete=false;
	security->owner_edge.ref=NULL;
	security->lease_edge.ref=NULL;
	security->owner_generation=0;
	if(last_generation!=UINT64_MAX)security->generation=++last_generation;
}

static void free_reservation(ipcbus_path_security*security){
	ipcbus_conn*owner,*lease;
	spinlock_lock(&ipcbus_ns_lock);
	security->revoking=true;
	spinlock_unlock(&ipcbus_ns_lock);
#ifdef CONFIG_FULL_SELFTEST
	void(*revoke_test_hook)(void)=ipcbus_path_revoke_test_hook;
	if(revoke_test_hook)revoke_test_hook();
#endif
	spinlock_lock(&ipcbus_ns_lock);
	detach_owner(security,NULL,false,&owner,&lease);
	spinlock_unlock(&ipcbus_ns_lock);
	if(owner)ipcbus_conn_shutdown(owner);
	spinlock_lock(&ipcbus_ns_lock);
	if(security->entry->security==security)security->entry->security=NULL;
	spinlock_unlock(&ipcbus_ns_lock);
	ipcbus_conn_put(owner);
	ipcbus_conn_put(lease);
	ipcbus_conn_put(security->manager);
	ipcbus_entry_put(security->entry);
	free(security);
}

int ipcbus_path_release(ipcbus_conn*manager,const char*path,const char*unit,uint64_t generation){
	ipcbus_entry*entry;
	ipcbus_path_security*security=NULL;
	int result;
	if(!manager_role())return EPERM;
	if((result=ipcbus_entry_get(IPCBUS_KIND_PATH,path,"",false,&entry)))return result;
	(void)mutex_lock_uninterruptible(&ipcbus_publication_lock);
	spinlock_lock(&ipcbus_ns_lock);
	if(!entry->security)result=ENOENT;
	else if(entry->security->manager!=manager||strcmp(entry->security->unit,unit))result=EPERM;
	else if(entry->security->generation!=generation)result=ESTALE;
	else if(entry->security->revoking)result=ECONNRESET;
	else{
		security=entry->security;
		security->revoking=true;
		list_queue_remove(&manager->reservations,&security->manager_node);
	}
	spinlock_unlock(&ipcbus_ns_lock);
	mutex_unlock(&ipcbus_publication_lock);
	if(security)free_reservation(security);
	ipcbus_entry_put(entry);
	return result;
}

static int authorize(ipcbus_path_security*security,ipcbus_conn*connection,task*caller){
	if(__atomic_load_n(&connection->closed,__ATOMIC_ACQUIRE))return ECONNRESET;
	if(!caller||caller->aux_role!=AUX_ROLE_SERVICE||strcmp(caller->aux_role_unit,security->unit))return EACCES;
	if(!ipcbus_path_is_bound(security))return EACCES;
	if(security->owner_edge.ref!=connection||security->owner_generation!=security->generation)return EACCES;
	if(security->revoking)return ECONNRESET;
	if(!security->lease_edge.ref)return ECONNRESET;
	if(__atomic_load_n(&security->lease_edge.ref->closed,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&security->manager->closed,__ATOMIC_ACQUIRE))return ECONNRESET;
	return 0;
}

bool ipcbus_path_allows_pool(ipcbus_conn*connection){
	task*caller=task_current();
	bool allowed=false;
	spinlock_lock(&ipcbus_ns_lock);
	for(list*node=connection->anchors.head;node;node=list_next(node)){
		ipcbus_path_security*security=container_of(node,ipcbus_path_security,owner_edge.node);
		if(!authorize(security,connection,caller)){
			allowed=true;
			break;
		}
	}
	spinlock_unlock(&ipcbus_ns_lock);
	return allowed;
}

static int path_claim(ipcbus_conn*connection,const char*path,bool publish){
	task*caller=task_current();
	ipcbus_entry*entry;
	char parent[IPCBUS_PATH_MAX];
	int result=0;
	if(__atomic_load_n(&connection->closed,__ATOMIC_ACQUIRE))return ECONNRESET;
	if(!strcmp(path,"/kernel")||!strncmp(path,"/kernel/",8))return EACCES;
	strlcpy(parent,path,sizeof(parent));
	for(;;){
		result=ipcbus_entry_get(IPCBUS_KIND_PATH,parent,"",false,&entry);
		if(!result){
			spinlock_lock(&ipcbus_ns_lock);
			ipcbus_path_security*security=entry->security;
			bool reserved=security!=NULL;
			if(security)result=authorize(security,connection,caller);
			spinlock_unlock(&ipcbus_ns_lock);
			ipcbus_entry_put(entry);
			if(reserved)return result;
		}else if(result!=ENOENT)return result;
		if(!strcmp(parent,"/"))return !publish||ipcbus_policy_allows(path)?0:EACCES;
		char*slash=strrchr(parent,'/');
		if(slash==parent)parent[1]=0;
		else *slash=0;
	}
}

int ipcbus_path_claim(ipcbus_conn*connection,const char*path){
	return path_claim(connection,path,true);
}

int ipcbus_path_observe(ipcbus_conn*connection,const char*path,bool activate){
	size_t length=strlen(path);
	int result=0;
	task*caller=task_current();
	if(activate&&manager_role()){
		ipcbus_entry*entry;
		if(!ipcbus_entry_get(IPCBUS_KIND_PATH,path,"",false,&entry)){
			spinlock_lock(&ipcbus_ns_lock);
			bool owned=entry->security&&entry->security->manager==connection;
			spinlock_unlock(&ipcbus_ns_lock);
			ipcbus_entry_put(entry);
			if(owned)return 0;
		}
	}
	if(strcmp(path,"/kernel")&&strncmp(path,"/kernel/",8)){
		result=path_claim(connection,path,false);
		if(result)return result;
	}
	spinlock_lock(&ipcbus_ns_lock);
	for(list*node=connections.head;node&&!result;node=list_next(node)){
		ipcbus_conn*manager=container_of(node,ipcbus_conn,registry_node);
		for(list*item=manager->reservations.head;item;item=list_next(item)){
			ipcbus_path_security*security=container_of(item,ipcbus_path_security,manager_node);
			const char*reserved=security->entry->key;
			if(length!=1&&(strncmp(reserved,path,length)||(reserved[length]&&reserved[length]!='/')))continue;
			if((result=authorize(security,connection,caller)))break;
		}
	}
	spinlock_unlock(&ipcbus_ns_lock);
	return result;
}

void ipcbus_path_disconnect(ipcbus_conn*connection){
	ipcbus_path_unregister(connection);
	/*
	 * Owner-side detach does not take the publication lock: its anchor is
	 * selected and removed under ns_lock.  Lease-side detach takes the
	 * publication lock before revoking the owner.
	 */
	bool publication_locked=false;
	for(;;){
		ipcbus_conn*owner=NULL,*lease=NULL;
		bool finish_owner=false;
		list*node;
		bool revoke;
#ifdef CONFIG_FULL_SELFTEST
		void(*test_hook)(ipcbus_conn*)=ipcbus_path_disconnect_test_hook;
		if(test_hook)test_hook(connection);
#endif
		spinlock_lock(&ipcbus_ns_lock);
		node=connection->anchors.head;
		revoke=!node;
		if(!node)node=connection->leases.head;
		if(!node){
			spinlock_unlock(&ipcbus_ns_lock);
			if(publication_locked)mutex_unlock(&ipcbus_publication_lock);
			break;
		}
		if(revoke&&!publication_locked){
			spinlock_unlock(&ipcbus_ns_lock);
			/*
			 * Publication creators hold this lock from path claim through name
			 * installation.  A lease-side detach must wait for that whole
			 * transaction before revoking the owner.
			 */
			(void)mutex_lock_uninterruptible(&ipcbus_publication_lock);
			publication_locked=true;
			continue;
		}
		ipcbus_path_security*security=revoke?
			container_of(node,ipcbus_path_security,lease_edge.node):
			container_of(node,ipcbus_path_security,owner_edge.node);
		bool close_owner=revoke&&security->owner_edge.ref&&
			security->lease_edge.ref==connection;
		detach_owner(security,connection,revoke,&owner,&lease);
		if(close_owner)finish_owner=ipcbus_conn_shutdown_begin(owner);
		spinlock_unlock(&ipcbus_ns_lock);
		if(publication_locked){
			mutex_unlock(&ipcbus_publication_lock);
			publication_locked=false;
		}
		if(finish_owner)ipcbus_conn_shutdown_finish(owner);
		ipcbus_conn_put(owner);
		ipcbus_conn_put(lease);
	}
	for(;;){
		list*node;
		ipcbus_path_security*security;
		spinlock_lock(&ipcbus_ns_lock);
		node=connection->reservations.head;
		spinlock_unlock(&ipcbus_ns_lock);
		if(!node)break;
		(void)mutex_lock_uninterruptible(&ipcbus_publication_lock);
		spinlock_lock(&ipcbus_ns_lock);
		node=connection->reservations.head;
		security=node?container_of(node,ipcbus_path_security,manager_node):NULL;
		if(security){
			security->revoking=true;
			list_queue_remove(&connection->reservations,&security->manager_node);
		}
		spinlock_unlock(&ipcbus_ns_lock);
		mutex_unlock(&ipcbus_publication_lock);
		if(!security)break;
		free_reservation(security);
	}
}
