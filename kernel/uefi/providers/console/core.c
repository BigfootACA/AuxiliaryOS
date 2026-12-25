/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"console-private.h"
#include"../discovery.h"
#include"../../domain/notification-call.h"
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/ns/capable.h>
#include<kernel/task/perm.h>
#include<kernel/tty/tty.h>

static efi_console_device*find_device(efi_console_state*state,uint64_t id){
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_console_device,node);
		if(device->source==EFI_CONSOLE_SOURCE_TTY&&device->record.id==id)return device;
	}
	return NULL;
}

typedef struct console_input_owner{
	list node;
	efi_domain*domain;
	uint64_t endpoint;
}console_input_owner;

static list*console_input_owners;
static spinlock console_owner_lock=spinlock_initiator;

/* Owner table scans and edits serialize on console_owner_lock alone:
 * devices_lock and provider call_lock are per console state, so two
 * Runtimes can race here. */
static int console_input_acquire(efi_domain*domain,uint64_t endpoint){
	console_input_owner*owner=zalloc(sizeof(*owner));
	if(!owner)return ENOMEM;
	owner->domain=domain;
	owner->endpoint=endpoint;
	uintn_t flags=spinlock_lock_irqsave(&console_owner_lock);
	for(list*l=list_first(console_input_owners);l;l=list_next(l)){
		container_val(existing,l,console_input_owner,node);
		if(existing->endpoint!=endpoint)continue;
		int r=existing->domain==domain?0:EBUSY;
		spinlock_unlock_irqrestore(&console_owner_lock,flags);
		free(owner);
		return r;
	}
	list_obj_add(&console_input_owners,&owner->node);
	spinlock_unlock_irqrestore(&console_owner_lock,flags);
	return 0;
}

static void console_input_release(efi_domain*domain,uint64_t endpoint){
	uintn_t flags=spinlock_lock_irqsave(&console_owner_lock);
	list*l=list_first(console_input_owners);
	while(l){
		container_val(owner,l,console_input_owner,node);
		l=list_next(l);
		if(owner->domain==domain&&owner->endpoint==endpoint){
			list_obj_strip(&console_input_owners,&owner->node);
			free(owner);
		}
	}
	spinlock_unlock_irqrestore(&console_owner_lock,flags);
}

static void console_input_release_endpoint(uint64_t endpoint){
	uintn_t flags=spinlock_lock_irqsave(&console_owner_lock);
	list*l=list_first(console_input_owners);
	while(l){
		container_val(owner,l,console_input_owner,node);
		l=list_next(l);
		if(owner->endpoint==endpoint){
			list_obj_strip(&console_input_owners,&owner->node);
			free(owner);
		}
	}
	spinlock_unlock_irqrestore(&console_owner_lock,flags);
}

static void console_input_release_domain(efi_domain*domain){
	uintn_t flags=spinlock_lock_irqsave(&console_owner_lock);
	list*l=list_first(console_input_owners);
	while(l){
		container_val(owner,l,console_input_owner,node);
		l=list_next(l);
		if(owner->domain!=domain)continue;
		list_obj_strip(&console_input_owners,&owner->node);
		free(owner);
	}
	spinlock_unlock_irqrestore(&console_owner_lock,flags);
}

static void console_input_release_domain_except(
	efi_domain*domain, uint64_t endpoint
)
{
	uintn_t flags = spinlock_lock_irqsave(&console_owner_lock);
	list *l = list_first(console_input_owners);

	while (l) {
		container_val(owner, l, console_input_owner, node);
		l = list_next(l);
		if (owner->domain != domain || owner->endpoint == endpoint)
			continue;
		list_obj_strip(&console_input_owners, &owner->node);
		free(owner);
	}
	spinlock_unlock_irqrestore(&console_owner_lock, flags);
}

static efi_status console_standard_status(int error){
	switch(error){
		case 0:return EFI_SUCCESS;
		case EAGAIN:return EFI_NOT_READY;
		case EINVAL:return EFI_INVALID_PARAMETER;
		case ENODEV:return EFI_NOT_FOUND;
		case EACCES:return EFI_ACCESS_DENIED;
		case EBUSY:return EFI_ACCESS_DENIED;
		case ECANCELED:return EFI_ABORTED;
		default:return EFI_DEVICE_ERROR;
	}
}

static efi_console_device*standard_for_source(efi_console_state*state,efi_console_source source);

/*
 * Which task made this Runtime decides what its consoles may be steered onto.
 * The credential is the builder's, saved with the provider state, never the
 * caller's: a worker or a service must not lend its own rights to an image it
 * happens to be running. Reading the credential rather than copying it lets a
 * builder's rights, dropped or taken back, count as they stand when a bind is
 * asked for, exactly as they would for an open(2) at that moment.
 *
 * A bind is then judged as opening the port's device node would be, since a
 * redirected ConIn is handed every keystroke the port receives, and a
 * redirected output console writes on it. The system console endpoint is where
 * the kernel's own console lives, so it asks for CAP_SYS_ADMIN besides.
 * Only a chosen endpoint is asked about: restoring with zero returns to the
 * console the Runtime was made with, which is no new reach and never refused.
 */
static int console_endpoint_permitted(efi_console_state*state,const tty_record*target,bool input){
	task*owner=state->owner;
	if(!owner||state->domain->private)return EACCES;
	if(target->console&&!task_capable(owner,NS_CAP_SYS_ADMIN))return EACCES;
	perm_cred cred;
	perm_cred_task(&cred,owner);
	int r=devfs_permission(FILE_CHAR,target->dev,&cred,input?PERM_READ:PERM_WRITE);
	if(!r)return 0;
	return r==EACCES?EACCES:ENODEV;
}

static int refresh_console(efi_domain*domain,void*data,efi_provider_refresh_kind kind){
	(void)domain;
	(void)kind;
	efi_console_state*state=data;
	/* An unprivileged image has its own standard streams, and no port besides. */
	if(domain->handoff==EFI_HANDOFF_VM||domain->private){
		int error=state->standard_ready?0:efi_console_prepare_standard(state,NULL);
		return error?:efi_console_worker_start(state);
	}
	uint64_t generation=tty_inventory_generation();
	if(generation==state->inventory_generation&&state->standard_ready&&!state->serial_pending)return efi_console_worker_start(state);
	size_t written=0,total=0;
	int r=tty_inventory_snapshot(NULL,0,&written,&total);
	if(r)return r;
	if(total>EFI_CONSOLE_DEVICE_LIMIT)return ENOSPC;
	tty_record*records=total?calloc(total,sizeof(*records)):NULL;
	if(total&&!records)return ENOMEM;
	if((r=tty_inventory_snapshot(records,total,&written,&total))||written<total){
		free(records);
		return r?:EAGAIN;
	}
	const tty_record*console=NULL;
	for(size_t i=0;i<written;i++)if(records[i].connected&&records[i].console){
		console=&records[i];
		break;
	}
	mutex_lock_uninterruptible(&state->devices_lock);
	bool serial_pending=false;
	bool recovery_pending=false;
	if(!state->standard_ready)r=efi_console_prepare_standard(state,console);
	for(size_t i=0;!r&&i<written;i++){
		if(!records[i].connected)continue;
		efi_console_device*device=find_device(state,records[i].id);
		if(!device)r=efi_console_publish_device(state,&records[i],&device);
		if(!r){
			int serial=efi_console_serial_publish(device);
			if(serial==EAGAIN||serial==EBUSY||serial==EPROBE_DEFER||serial==ENODATA)serial_pending=true;
			else if(serial){
				if(serial!=device->serial_error)log_warn("EFI SerialIo %s: %s",device->record.name,strerror(serial));
			}
			device->serial_error=serial;
		}
	}
	for(list*l=list_first(state->devices);!r&&l;l=list_next(l)){
		container_val(device,l,efi_console_device,node);
		if(device->source!=EFI_CONSOLE_SOURCE_TTY||!device->present)continue;
		bool found=false;
		for(size_t i=0;i<written;i++)if(records[i].id==device->record.id&&records[i].connected)found=true;
		if(found)continue;
		__atomic_store_n(&device->present,false,__ATOMIC_RELEASE);
		__atomic_store_n(&device->input_error,true,__ATOMIC_RELEASE);
		efi_protocol_remove_handle(state->domain,device->handle);
		for(efi_console_wait_kind wait=0;wait<EFI_CONSOLE_WAIT_COUNT;wait++)if(device->wait_events[wait])
			(void)efi_event_signal_pin(state->domain,device->wait_events[wait]);
	}
	if(!r&&console&&state->standard_ready)for(unsigned role=EFI_CONSOLE_SOURCE_STANDARD_INPUT;
		role<=EFI_CONSOLE_SOURCE_STANDARD_ERROR;role++){
		efi_console_device*standard=standard_for_source(state,(efi_console_source)role);
		bool input=role==EFI_CONSOLE_SOURCE_STANDARD_INPUT;
		if(!standard)continue;
		standard->boot_endpoint=console->id;
		tty_record current;
		bool readable=standard->endpoint&&!tty_endpoint_record_get(standard->endpoint,&current);
		bool stale=!__atomic_load_n(&standard->present,__ATOMIC_ACQUIRE)||!readable||
			!current.connected||!(input?current.input:current.output);
		if(!stale&&!standard->bound_endpoint&&current.id!=console->id)stale=true;
		if(!stale&&input&&!standard->keys_rx)stale=true;
			if(!stale)continue;
			standard->recovery_attempts++;
		tty_endpoint*boot=tty_endpoint_get_by_id(standard->boot_endpoint);
			if(!boot){
				recovery_pending=true;
				continue;
			}
		tty_record target;
		if(tty_endpoint_record_get(boot,&target)||!target.connected||(input?!target.input:!target.output)){
			tty_endpoint_put(boot);
			continue;
		}
			int recovery=input?console_input_acquire(domain,target.id):0;
			bool owner_added=!recovery&&input&&standard->input_owner_endpoint!=target.id;
			if(!recovery)recovery=efi_console_rebind_standard(standard,boot,0,&target);
			if(recovery){
				recovery_pending=true;
				if(owner_added)console_input_release(domain,target.id);
				else if(input&&standard->recovery_attempts>=2&&standard->input_owner_endpoint){
					console_input_release(domain,standard->input_owner_endpoint);
					standard->input_owner_endpoint=0;
				}
			}
			else{
				standard->recovery_attempts=0;
				if(input&&standard->input_owner_endpoint&&standard->input_owner_endpoint!=target.id)
					console_input_release(domain,standard->input_owner_endpoint);
				if(input)standard->input_owner_endpoint=target.id;
				if(input)(void)efi_console_worker_start_locked(state);
			}
	}
	if(!r&&!recovery_pending)state->inventory_generation=generation;
	state->serial_pending=serial_pending;
	mutex_unlock(&state->devices_lock);
	free(records);
	if(!r)r=efi_console_worker_start(state);
	return r?:serial_pending||recovery_pending?EAGAIN:0;
}

static bool interface_matches(efi_console_device*device,efi_console_method method,uintn_t address){
	if(method<=EFI_CONSOLE_TEXT_CURSOR)return device->output_address&&address==device->output_address;
	if(method<=EFI_CONSOLE_INPUT_READ)return device->input_address&&address==device->input_address;
	if(method<=EFI_CONSOLE_INPUT_UNREGISTER_NOTIFY)return device->input_ex_address&&address==device->input_ex_address;
	return device->serial_supported&&device->serial_address&&address==device->serial_address;
}

static efi_status invoke_console(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	efi_console_state*state=data;
	if(method>=EFI_CONSOLE_METHOD_COUNT)return EFI_UNSUPPORTED;
	if(method==EFI_CONSOLE_SELECT||method==EFI_CONSOLE_BOUND){
		efi_console_source source=(efi_console_source)args[0];
		if(method==EFI_CONSOLE_SELECT)return console_standard_status(efi_console_select(domain,source,args[1]));
		if(!efi_service_protocol_output(domain->mm,args[1],sizeof(uint64_t)))
			return EFI_INVALID_PARAMETER;
		uint64_t bound=efi_console_bound(domain,source);
		if(bound==UINT64_MAX)return EFI_INVALID_PARAMETER;
		return mm_copy_to_user(domain->mm,args[1],&bound,sizeof(bound))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
	}
	efi_console_device*found=NULL;
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_console_device,node);
		if(method<=EFI_CONSOLE_TEXT_CURSOR&&args[0]==
			mm_phys_to_virt(state->domain->tables)+offsetof(efi_execution_tables,output)+
			(size_t)(device==state->standard_error?1:0)*sizeof(efi_simple_text_output_protocol)&&
			(device==state->standard_output||device==state->standard_error)){
			found=device;
			break;
		}
		if(!interface_matches(device,(efi_console_method)method,args[0]))continue;
		found=device;
		break;
	}
	mutex_unlock(&state->devices_lock);
	if(!found)return EFI_INVALID_PARAMETER;
	if(method<=EFI_CONSOLE_TEXT_CURSOR)return efi_console_text(found,(efi_console_method)method,args);
	if(method<=EFI_CONSOLE_INPUT_UNREGISTER_NOTIFY)return efi_console_input(found,(efi_console_method)method,args);
	return efi_console_serial(found,(efi_console_method)method,args);
}

static efi_console_device*standard_for_source(efi_console_state*state,efi_console_source source){
	switch(source){
		case EFI_CONSOLE_SOURCE_STANDARD_INPUT:return state->standard_input;
		case EFI_CONSOLE_SOURCE_STANDARD_OUTPUT:return state->standard_output;
		case EFI_CONSOLE_SOURCE_STANDARD_ERROR:return state->standard_error;
		default:return NULL;
	}
}

/*
 * Bind one standard console of this Runtime to the port with the given TTY
 * endpoint id; zero restores the boot console. Images reach this through the
 * EFI_CONSOLE_SELECT method, so a Runtime can only steer its own consoles,
 * and a redirected ConIn must exclusively own its port's input among
 * Runtimes. Which port may be chosen is decided as an open of its device node
 * would be, by the credential of the task that made this Runtime, and the
 * system console endpoint asks for CAP_SYS_ADMIN besides. A redirected ConOut
 * and StdErr still prefer the calling thread's redirected standard files over
 * the bound port. Restoring with zero is never refused, so a Runtime never
 * strands on a dead or a no-longer-permitted endpoint.
 */
int efi_console_select(efi_domain*domain,efi_console_source source,uint64_t endpoint){
	if(!domain)return EINVAL;
	efi_console_state*state=efi_provider_state(domain,EFI_PROVIDER_CONSOLE);
	if(!state)return ENODEV;
	mutex_lock_uninterruptible(&state->devices_lock);
	int r=0;
	bool owned=false;
	tty_endpoint*next=NULL;
	tty_record target;
	uint64_t bound=0;
	uint64_t wanted=0;
	efi_console_device*device=NULL;
	bool boot_select=false;
	if(!efi_event_live(domain))r=ECANCELED;
	else if(!state->standard_ready)r=EAGAIN;
	else if(source==EFI_CONSOLE_SOURCE_TTY)r=EINVAL;
		else{
			device=standard_for_source(state,source);
			if(!device)r=ENODEV;
			else{
				/* A boot-id selection is a restore request. */
				wanted=endpoint;
				if(endpoint&&endpoint==device->boot_endpoint)wanted=0;
				boot_select=endpoint&&endpoint==device->boot_endpoint&&!device->bound_endpoint;
				if(device->bound_endpoint!=wanted||boot_select){
					bound=wanted;
					next=tty_endpoint_get_by_id(wanted?:device->boot_endpoint);
					if(!next)r=ENODEV;
				}
			}
			if(!r&&next){
				bool input=source==EFI_CONSOLE_SOURCE_STANDARD_INPUT;
				if(tty_endpoint_record_get(next,&target)||!target.connected)r=ENODEV;
				else if(!(input?target.input:target.output))r=EINVAL;
				else if(boot_select&&input&&console_endpoint_permitted(state,&target,input))r=EACCES;
				else if(wanted&&console_endpoint_permitted(state,&target,input))r=EACCES;
				else if(input){
					if(wanted){
						int acquire=console_input_acquire(domain,target.id);
						if(acquire)r=acquire;
						else owned=true;
					}
				}
				if(r&&next)tty_endpoint_put(next);
				if(r)next=NULL;
			}
			if(!r&&next){
				bool input=source==EFI_CONSOLE_SOURCE_STANDARD_INPUT;
				r=efi_console_rebind_standard(device,next,bound,&target);
				if(r){
						if(owned)console_input_release(domain,target.id);
				}
				else{
					if(input){
						if(wanted&&device->input_owner_endpoint&&
							device->input_owner_endpoint!=target.id)
							console_input_release_endpoint(device->input_owner_endpoint);
						if(wanted)device->input_owner_endpoint=target.id;
						else{
							if(device->input_owner_endpoint)
								console_input_release(domain,device->input_owner_endpoint);
							device->input_owner_endpoint=0;
						}
					}
					}
			}
			if(!r&&source==EFI_CONSOLE_SOURCE_STANDARD_INPUT)r=efi_console_worker_start_locked(state);
	}
	mutex_unlock(&state->devices_lock);
	return r;
}

uint64_t efi_console_bound(efi_domain*domain,efi_console_source source){
	if(!domain)return UINT64_MAX;
	efi_console_state*state=efi_provider_state(domain,EFI_PROVIDER_CONSOLE);
	if(!state)return UINT64_MAX;
	uint64_t result=UINT64_MAX;
	mutex_lock_uninterruptible(&state->devices_lock);
	efi_console_device*device=standard_for_source(state,source);
	if(device&&state->standard_ready)result=device->bound_endpoint;
	mutex_unlock(&state->devices_lock);
	return result;
}

static int create_console(efi_domain*domain,void**output){
	int r=tty_init();
	if(r&&r!=ENODEV)return r;
	efi_console_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	state->domain=domain;
	task*builder=task_current();
	if(builder)state->owner=task_get(builder);
	mutex_init(&state->devices_lock,"efi-console-devices");
	spinlock_init(&state->worker_lock);
	state->worker_wait=(wait_queue)wait_queue_initiator("efi-console-input");
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_CONSOLE,EFI_CONSOLE_METHOD_COUNT,&state->stubs);
	if(status!=EFI_SUCCESS){
		if(state->owner)task_put(state->owner);
		free(state);
		return ENOMEM;
	}
	*output=state;
	return 0;
}

void efi_console_quiesce(efi_domain*domain,void*data){
	(void)domain;
	efi_console_state*state=data;
	efi_console_worker_stop(state);
	mutex_lock_uninterruptible(&state->devices_lock);
	efi_console_quiesce_inputs(state);
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_console_device,node);
		/* Keep ConIn's subscription until a handoff is committed. */
		if(device!=state->standard_input&&device->keys_rx){
			tty_rx_unsubscribe(device->keys_rx);
			device->keys_rx=NULL;
		}
		if(device->serial_rx){
			tty_rx_unsubscribe(device->serial_rx);
			device->serial_rx=NULL;
		}
		efi_console_notifications_clear(device);
		for(efi_console_wait_kind wait=0;wait<EFI_CONSOLE_WAIT_COUNT;wait++)if(device->wait_handles[wait])
			(void)efi_event_set_readiness(state->domain,device->wait_handles[wait],NULL,NULL);
	}
	console_input_release_domain_except(
		domain, state->standard_input ?
			state->standard_input->input_owner_endpoint : 0
	);
	mutex_unlock(&state->devices_lock);
}

static void destroy_console(efi_domain*domain,void*data){
	efi_console_state*state=data;
	efi_console_quiesce(domain,data);
	while(state->devices){
		container_val(device,list_first(state->devices),efi_console_device,node);
		list_obj_strip(&state->devices,&device->node);
		efi_console_destroy_device(device);
	}
	console_input_release_domain(domain);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	if(state->owner)task_put(state->owner);
	free(state);
}

static void remove_image(efi_domain*domain,void*data,efi_image_record*image){
	(void)domain;
	efi_console_state*state=data;
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_console_device,node);
		efi_key_notifications_remove_image(&device->notifications,image);
	}
	for(list*l=list_first(state->inputs);l;l=list_next(l)){
		container_val(device,l,efi_console_device,node);
		efi_key_notifications_remove_image(&device->notifications,image);
	}
	mutex_unlock(&state->devices_lock);
}

static unsigned console_argument_count(unsigned method){
	static const uint8_t counts[EFI_CONSOLE_METHOD_COUNT]={
		[EFI_CONSOLE_TEXT_RESET]=2,
		[EFI_CONSOLE_TEXT_OUTPUT]=2,
		[EFI_CONSOLE_TEXT_TEST]=2,
		[EFI_CONSOLE_TEXT_QUERY_MODE]=4,
		[EFI_CONSOLE_TEXT_SET_MODE]=2,
		[EFI_CONSOLE_TEXT_SET_ATTRIBUTE]=2,
		[EFI_CONSOLE_TEXT_CLEAR]=1,
		[EFI_CONSOLE_TEXT_POSITION]=3,
		[EFI_CONSOLE_TEXT_CURSOR]=2,
		[EFI_CONSOLE_INPUT_RESET]=2,
		[EFI_CONSOLE_INPUT_READ]=2,
		[EFI_CONSOLE_INPUT_EX_RESET]=2,
		[EFI_CONSOLE_INPUT_EX_READ]=2,
		[EFI_CONSOLE_INPUT_SET_STATE]=2,
		[EFI_CONSOLE_INPUT_REGISTER_NOTIFY]=4,
		[EFI_CONSOLE_INPUT_UNREGISTER_NOTIFY]=2,
		[EFI_CONSOLE_SERIAL_RESET]=1,
		[EFI_CONSOLE_SERIAL_SET_ATTRIBUTES]=7,
		[EFI_CONSOLE_SERIAL_SET_CONTROL]=2,
		[EFI_CONSOLE_SERIAL_GET_CONTROL]=2,
		[EFI_CONSOLE_SERIAL_WRITE]=3,
		[EFI_CONSOLE_SERIAL_READ]=3,
		[EFI_CONSOLE_SELECT]=2,
		[EFI_CONSOLE_BOUND]=2,
	};
	return method<ARRAY_SIZE(counts)?counts[method]:0;
}

static const efi_provider_ops console_provider={
	.vm_safe=true,
	.type=EFI_PROVIDER_CONSOLE,
	.create=create_console,
	.refresh=refresh_console,
	.destroy=destroy_console,
	.quiesce=efi_console_quiesce,
	.image_remove=remove_image,
	.argument_count=console_argument_count,
	.invoke=invoke_console,
};

REGISTER_EFI_PROVIDER(console_provider);

static void tty_changed(uint64_t generation){
	(void)generation;
	efi_provider_discovery_changed();
}

REGISTER_TTY_OBSERVER(efi_console,tty_changed);
