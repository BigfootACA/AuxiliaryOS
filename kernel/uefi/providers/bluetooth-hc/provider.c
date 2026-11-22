/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "../provider-private.h"
#include "../../execution/execution-private.h"
#include <efi/protocols/bluetooth_hc.h>
#include <kernel/bluetooth/hci_core.h>
#include <kernel/core/skbuff.h>
#include <kernel/firmware/efi-protocol.h>
#include <kernel/ns/capable.h>
#include <kernel/task/task-api.h>
#include <kernel/time/timer.h>
#include <stdlib.h>

#define BLUETOOTH_HC_REPLY_LIMIT 64U

typedef struct bluetooth_hc_state{
	uintn_t backing;
	uintn_t stubs;
	struct hci_dev*hdev;
	struct hci_event_listener listener;
	bool subscribed;
	bool event_loss;
	bool stopping;
	mutex reply_lock,command_lock;
	struct sk_buff_head replies;
}bluetooth_hc_state;

static void wake_receivers(bluetooth_hc_state*state){
	uintn_t flags=spinlock_lock_irqsave(&state->hdev->lock);
	wait_queue_wake_all(&state->hdev->cmd_wait);
	spinlock_unlock_irqrestore(&state->hdev->lock,flags);
}

static void quiesce(efi_domain*domain,void*data){
	(void)domain;
	bluetooth_hc_state*state=data;
	if(!state||!state->hdev)return;
	uintn_t flags=spinlock_lock_irqsave(&state->hdev->lock);
	state->stopping=true;
	wait_queue_wake_all(&state->hdev->cmd_wait);
	spinlock_unlock_irqrestore(&state->hdev->lock,flags);
}

static void destroy_state(efi_domain*domain,bluetooth_hc_state*state){
	if(!state)return;
	if(state->subscribed)hci_event_unsubscribe(state->hdev,&state->listener);
	mutex_lock_uninterruptible(&state->reply_lock);
	struct sk_buff*reply;
	while((reply=__skb_dequeue(&state->replies)))kfree_skb(reply);
	mutex_unlock(&state->reply_lock);
	if(state->backing){
		efi_protocol_remove_handle(domain,state->backing);
		(void)efi_domain_free_owned(domain,state->backing,1);
	}
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	if(state->hdev)hci_put_dev(state->hdev);
	free(state);
}

static int receive_controller_event(void*context,const struct sk_buff*event){
	bluetooth_hc_state*state=context;
	struct sk_buff*copy=bt_skb_alloc(event->len,GFP_KERNEL);
	if(!copy){
		mutex_lock_uninterruptible(&state->reply_lock);
		state->event_loss=true;
		mutex_unlock(&state->reply_lock);
		wake_receivers(state);
		return ENOMEM;
	}
	skb_put_data(copy,event->data,event->len);
	mutex_lock_uninterruptible(&state->reply_lock);
	if(!state->event_loss&&skb_queue_len(&state->replies)<BLUETOOTH_HC_REPLY_LIMIT){
		__skb_queue_tail(&state->replies,copy);
		copy=NULL;
	}else state->event_loss=true;
	mutex_unlock(&state->reply_lock);
	wake_receivers(state);
	if(copy){kfree_skb(copy);return ENOSPC;}
	return 0;
}

static efi_status guest_buffer(efi_domain*domain,const uint64_t*args,uintn_t*size,
	uint8_t**buffer){
	if(!args[1]||!args[2]||args[1]>UINTN_MAX||args[2]>UINTN_MAX||
		!efi_provider_user_range(domain->mm,args[1],sizeof(*size),VM_READ|VM_WRITE)||
		mm_copy_from_user(domain->mm,size,args[1],sizeof(*size))||!(*size)||
		*size>HCI_MAX_ACL_SIZE+4U||
		!efi_provider_user_range(domain->mm,args[2],*size,VM_READ))return EFI_INVALID_PARAMETER;
	if(!(*buffer=malloc(*size)))return EFI_OUT_OF_RESOURCES;
	if(mm_copy_from_user(domain->mm,*buffer,args[2],*size)){free(*buffer);*buffer=NULL;return EFI_INVALID_PARAMETER;}
	return EFI_SUCCESS;
}

static efi_status send_command(efi_domain*domain,bluetooth_hc_state*state,const uint64_t*args){
	uintn_t size;
	uint8_t*buffer=NULL;
	efi_status status=guest_buffer(domain,args,&size,&buffer);
	if(status!=EFI_SUCCESS)return status;
	if(size<3U||size>258U||buffer[2]!=(uint8_t)(size-3U)){
		free(buffer);
		return EFI_INVALID_PARAMETER;
	}
	mutex_lock_uninterruptible(&state->command_lock);
	mutex_lock_uninterruptible(&state->reply_lock);
	bool full=state->event_loss||skb_queue_len(&state->replies)>=BLUETOOTH_HC_REPLY_LIMIT;
	mutex_unlock(&state->reply_lock);
	if(full)status=EFI_OUT_OF_RESOURCES;
	else{
		int error=hci_cmd_sync_raw(state->hdev,bt_get_le16(buffer),buffer[2],buffer+3,
			HCI_INIT_TIMEOUT,&state->listener);
		if(error)status=error==ENOMEM||error==ENOSPC?EFI_OUT_OF_RESOURCES:EFI_DEVICE_ERROR;
	}
	mutex_unlock(&state->command_lock);
	free(buffer);
	return status;
}

static efi_status receive_event(efi_domain*domain,bluetooth_hc_state*state,const uint64_t*args){
	uintn_t size;
	uint64_t started=timer_read_milliseconds();
	if(!args[1]||!args[2]||
		!efi_provider_user_range(domain->mm,args[1],sizeof(size),VM_READ|VM_WRITE) ||
		mm_copy_from_user(domain->mm,&size,args[1],sizeof(size)) || !size || size>4096U ||
		!efi_provider_user_range(domain->mm,args[2],size,VM_WRITE))return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&state->reply_lock);
	struct sk_buff*reply;
	while(!(reply=skb_peek(&state->replies))){
		if(state->event_loss){
			state->event_loss=false;
			mutex_unlock(&state->reply_lock);
			return EFI_DEVICE_ERROR;
		}
		uintn_t flags=spinlock_lock_irqsave(&state->hdev->lock);
		if(state->stopping||!state->hdev->opened||state->hdev->closing||
			state->hdev->quiescing||state->hdev->unregistering||state->hdev->faulted){
			spinlock_unlock_irqrestore(&state->hdev->lock,flags);
			mutex_unlock(&state->reply_lock);
			return EFI_DEVICE_ERROR;
		}
		uint64_t elapsed=timer_read_milliseconds()-started;
		if(args[3]&&elapsed>=args[3]){
			spinlock_unlock_irqrestore(&state->hdev->lock,flags);
			mutex_unlock(&state->reply_lock);
			return EFI_TIMEOUT;
		}
		mutex_unlock(&state->reply_lock);
		int error=args[3]?wait_queue_wait_guarded_irqsave_timeout(
			&state->hdev->cmd_wait,&state->hdev->lock,&flags,args[3]-elapsed):
			wait_queue_wait_guarded_irqsave(&state->hdev->cmd_wait,&state->hdev->lock,&flags);
		spinlock_unlock_irqrestore(&state->hdev->lock,flags);
		if(error)return error==ETIMEDOUT?EFI_TIMEOUT:EFI_DEVICE_ERROR;
		mutex_lock_uninterruptible(&state->reply_lock);
	}
	if(size<reply->len){
		uintn_t required=reply->len;
		if(mm_copy_to_user(domain->mm,args[1],&required,sizeof(required))){
			mutex_unlock(&state->reply_lock);
			return EFI_INVALID_PARAMETER;
		}
		mutex_unlock(&state->reply_lock);
		return EFI_BUFFER_TOO_SMALL;
	}
	uintn_t actual=reply->len;
	efi_status status=mm_copy_to_user(domain->mm,args[2],reply->data,actual) ||
		mm_copy_to_user(domain->mm,args[1],&actual,sizeof(actual))?
		EFI_INVALID_PARAMETER:EFI_SUCCESS;
	if(status==EFI_SUCCESS){
		(void)__skb_dequeue(&state->replies);
		kfree_skb(reply);
	}
	mutex_unlock(&state->reply_lock);
	return status;
}

static efi_status send_acl(efi_domain*domain,bluetooth_hc_state*state,const uint64_t*args){
	uintn_t size;
	uint8_t*buffer=NULL;
	efi_status status=guest_buffer(domain,args,&size,&buffer);
	if(status!=EFI_SUCCESS)return status;
	if(size<4U||size-4U>HCI_MAX_ACL_SIZE||bt_get_le16(buffer+2)!=size-4U){
		free(buffer);
		return EFI_INVALID_PARAMETER;
	}
	struct sk_buff*skb=bt_skb_alloc(size,GFP_KERNEL);
	if(!skb)status=EFI_OUT_OF_RESOURCES;
	else{
		hci_skb_pkt_type(skb)=HCI_ACLDATA_PKT;
		skb_put_data(skb,buffer,size);
		int error=hci_send_frame(state->hdev,skb);
		if(error)status=EFI_DEVICE_ERROR;
	}
	free(buffer);
	return status;
}

static efi_status invoke(efi_domain*domain,bluetooth_hc_state*state,unsigned method,const uint64_t*args){
	if(!state||!state->hdev||!state->backing||!args||args[0]!=state->backing)
		return EFI_INVALID_PARAMETER;
	task*caller=task_current();
	if(!caller||caller->euid||!task_capable(caller,NS_CAP_NET_ADMIN))return EFI_ACCESS_DENIED;
	if(method==0)return send_command(domain,state,args);
	if(method==1)return receive_event(domain,state,args);
	if(method==3)return send_acl(domain,state,args);
	return EFI_UNSUPPORTED;
}

static int create(efi_domain*domain,void**data){
	bluetooth_hc_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	*data=state;
	mutex_init(&state->reply_lock,"efi-bluetooth-reply");
	mutex_init(&state->command_lock,"efi-bluetooth-command");
	skb_queue_head_init(&state->replies);
	state->hdev=hci_get_first_dev();
	if(!state->hdev)return 0;
	state->listener.receive=receive_controller_event;
	state->listener.context=state;
	if(hci_event_subscribe(state->hdev,&state->listener))goto fail;
	state->subscribed=true;
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_BLUETOOTH_HC,9,&state->stubs);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->backing);
	if(status!=EFI_SUCCESS)goto fail;
	efi_bluetooth_hc_protocol protocol={0};
	for(unsigned method=0;method<9;method++)((uintn_t*)&protocol)[method]=state->stubs+method*EFI_PROVIDER_STUB_SIZE;
	if(mm_copy_to_user(domain->mm,state->backing,&protocol,sizeof(protocol))){status=EFI_DEVICE_ERROR;goto fail;}
	efi_protocol_binding binding={gEfiBluetoothHcProtocolGuid,state->backing};
	status=efi_protocol_install_many(domain,&state->backing,&binding,1,false,false,NULL,NULL);
	if(status==EFI_SUCCESS)return 0;
fail:
	destroy_state(domain,state);
	*data=NULL;
	return ENODEV;
}

static unsigned argument_count(unsigned method){
	static const uint8_t counts[9]={4,4,6,4,4,6,4,4,6};
	return method<ARRAY_SIZE(counts)?counts[method]:0;
}

static const efi_provider_ops bluetooth_hc_provider={
	.type=EFI_PROVIDER_BLUETOOTH_HC,
	.create=create,
	.destroy=(void(*)(efi_domain*,void*))destroy_state,
	.quiesce=quiesce,
	.concurrent_calls=true,
	.argument_count=argument_count,
	.invoke=(efi_status(*)(efi_domain*,void*,unsigned,const uint64_t*))invoke,
};

REGISTER_EFI_PROVIDER(bluetooth_hc_provider);
