#include"epoll-private.h"

static void epoll_free_watches(epoll_watch*watch){
	while(watch){
		epoll_watch*next=watch->next;
		if(watch->notify_ep){
			wait_queue_wake(&watch->notify_ep->control_wait);
			epoll_instance_put(watch->notify_ep);
		}
		file_unref(watch->target);
		free(watch);
		watch=next;
	}
}

static epoll_watch*epoll_detach_locked(epoll_instance*ep){
	epoll_instance**at;
	epoll_watch*watches;
	if(!ep||ep->closed)return NULL;
	for(at=&epoll_instances;*at&&*at!=ep;at=&(*at)->next);
	if(*at)*at=ep->next;
	ep->next=NULL;
	ep->closed=true;
	watches=ep->watches;
	ep->watches=NULL;
	ep->cursor=NULL;
	return watches;
}

static int epoll_file_close(file*fo){
	epoll_instance*ep=fo?fo->private:NULL;
	epoll_watch*watches;
	if(!ep)return 0;
	spinlock_lock(&epoll_lock);
	watches=epoll_detach_locked(ep);
	spinlock_unlock(&epoll_lock);
	wait_queue_wake(&ep->control_wait);
	epoll_free_watches(watches);
	fo->private=NULL;
	epoll_instance_put(ep);
	return 0;
}

const file_operations epoll_file_ops={
	.close=epoll_file_close,
	.poll=epoll_file_poll,
};

/* Remove watches when no descriptor (or descriptor in transit) names f. */
void epoll_release_file(file*f){
	epoll_watch*dead=NULL;
	epoll_instance*ep;
	if(unlikely(!f))return;
	spinlock_lock(&epoll_lock);
	for(ep=epoll_instances;ep;ep=ep->next){
		epoll_watch**at=&ep->watches;
		epoll_watch*notify=NULL;
		while(*at){
			epoll_watch*watch=*at;
			if(watch->target!=f){
				at=&watch->next;
				continue;
			}
			*at=watch->next;
			if(ep->cursor==watch)ep->cursor=watch->next?:ep->watches;
			if(!notify)notify=watch;
			watch->next=dead;
			dead=watch;
		}
		if(notify)notify->notify_ep=epoll_instance_get_locked(ep);
	}
	spinlock_unlock(&epoll_lock);
	epoll_free_watches(dead);
}

static int epoll_create_file(int flags,file**out){
	epoll_instance*ep;
	file*fo;
	if(unlikely(!out||flags&~O_CLOEXEC))return EINVAL;
	*out=NULL;
	if(unlikely(!(ep=zalloc(sizeof(*ep)))||!(fo=file_new()))){
		free(ep);
		return ENOMEM;
	}
	ep->owner=fo;
	ep->control_wait=wait_queue_initiator("epoll-control");
	ep->refs=1;
	fo->ops=&epoll_file_ops;
	fo->private=ep;
	fo->type=FILE_NORMAL;
	fo->mode=S_IRUSR|S_IWUSR;
	strlcpy(fo->name,"anon_inode:[eventpoll]",sizeof(fo->name));
	spinlock_lock(&epoll_lock);
	ep->next=epoll_instances;
	epoll_instances=ep;
	spinlock_unlock(&epoll_lock);
	*out=fo;
	return 0;
}

static intn_t sys_epoll_create1(
	uintn_t flags,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	file*fo;
	int fd,r;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if((r=epoll_create_file((int)flags,&fo))!=0)return -r;
	fd=fd_install(fo,0,has_bit(flags,O_CLOEXEC)?FD_CLOEXEC:0);
	if(fd<0)file_unref(fo);
	return fd;
}

static intn_t sys_epoll_create_compat(
	uintn_t size,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	if((int)(uint32_t)size<=0)return -EINVAL;
	return sys_epoll_create1(0,a1,a2,a3,a4,a5);
}

static intn_t sys_epoll_ctl(
	uintn_t epfd_value,uintn_t op_value,uintn_t fd_value,uintn_t event_ptr,
	uintn_t a4,uintn_t a5
){
	file*epfile=NULL,*target=NULL;
	epoll_instance*ep;
	epoll_watch*watch=NULL,**at;
	epoll_watch*candidate=NULL;
	struct epoll_event event;
	mm_struct*mm=task_current()?task_current()->mm:NULL;
	int epfd=(int)(intn_t)epfd_value,fd=(int)(intn_t)fd_value;
	int op=(int)(intn_t)op_value,r=0;
	(void)a4;(void)a5;
	if(unlikely(!(epfile=fd_get(epfd))))return -EBADF;
	if(unlikely(!(ep=epoll_from_file(epfile)))){
		r=EINVAL;
		goto done;
	}
	if(unlikely(!(target=fd_get_inflight(fd)))){
		r=EBADF;
		goto done;
	}
	if(unlikely(target==epfile)){
		r=EINVAL;
		goto done;
	}
	if(unlikely(!file_can_poll(target))){
		r=EPERM;
		goto done;
	}
	if(op==EPOLL_CTL_ADD||op==EPOLL_CTL_MOD){
		if(unlikely(!event_ptr||!mm||mm_copy_from_user(
			mm,&event,event_ptr,sizeof(event)
		)!=0)){
			r=EFAULT;
			goto done;
		}
		if((event.events&EPOLLEXCLUSIVE)&&(op!=EPOLL_CTL_ADD||epoll_from_file(target)||(event.events&~EPOLL_EXCLUSIVE_ALLOWED))){
			r=EINVAL;
			goto done;
		}
	}else if(op!=EPOLL_CTL_DEL){
		r=EINVAL;
		goto done;
	}
	if(op==EPOLL_CTL_ADD){
		if(unlikely(!(candidate=zalloc(sizeof(*candidate))))){
			r=ENOMEM;
			goto done;
		}
		candidate->target=file_ref(target);
		candidate->fd=fd;
		candidate->event=event;
	}
	spinlock_lock(&epoll_lock);
	if(ep->closed){
		r=EBADF;
		goto unlock;
	}
	watch=epoll_find_locked(ep,target,fd);
	switch(op){
		case EPOLL_CTL_ADD:
			if(watch){
				r=EEXIST;
				break;
			}
			watch=candidate;
			watch->next=ep->watches;
			ep->watches=watch;
			if(epoll_from_file(target)&&!epoll_graph_valid_locked()){
				ep->watches=watch->next;
				watch->next=NULL;
				r=ELOOP;
				break;
			}
			candidate=NULL;
			if(!ep->cursor)ep->cursor=watch;
			break;
		case EPOLL_CTL_MOD:
			if(!watch){
				r=ENOENT;
				break;
			}
			if((event.events|watch->event.events)&EPOLLEXCLUSIVE){
				r=EINVAL;
				break;
			}
			watch->event=event;
			watch->disabled=false;
			watch->edge_ready=false;
			watch->signature=0;
			watch->delivery_token=0;
			break;
		case EPOLL_CTL_DEL:
			if(!watch){
				r=ENOENT;
				break;
			}
			for(at=&ep->watches;*at&&*at!=watch;at=&(*at)->next);
			if(*at){
				*at=watch->next;
				if(ep->cursor==watch)ep->cursor=watch->next?:ep->watches;
			}
			break;
	}
	unlock:
	spinlock_unlock(&epoll_lock);
	if(!r)wait_queue_wake(&ep->control_wait);
	if(!r&&op==EPOLL_CTL_DEL){
		file_unref(watch->target);
		free(watch);
	}
	done:
	if(candidate){
		file_unref(candidate->target);
		free(candidate);
	}
	if(target){
		file_fd_unref(target);
		file_unref(target);
	}
	file_unref(epfile);
	return r?-r:0;
}

REGISTER_SYSCALL(
	epoll_create1,SYS_epoll_create1,"epoll_create1",sys_epoll_create1
);
REGISTER_SYSCALL(epoll_ctl,SYS_epoll_ctl,"epoll_ctl",sys_epoll_ctl);
REGISTER_SYSCALL_INTERNAL(
	epoll_create_compat,SYS_compat_epoll_create,
	"epoll_create",sys_epoll_create_compat
);
