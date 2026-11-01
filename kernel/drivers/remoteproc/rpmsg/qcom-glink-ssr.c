#define TAG "qcom-glink-ssr"
#include<defines.h>
#include<errno.h>
#include<endian.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/remoteproc/rpmsg.h>
#include"../qcom-ssr.h"

typedef struct glink_ssr{
	struct glink_ssr*next;
	rpmsg_endpoint*endpoint;
	spinlock lock;
	completion done;
	uint32_t sequence;
	bool pending;
}glink_ssr;

static mutex peers_lock=mutex_initiator("glink-ssr-peers");
static glink_ssr*peers;

static int glink_ssr_receive(
	rpmsg_device*rpdev,const void*data,size_t length,void*private,uint32_t source
){
	glink_ssr*peer=rpdev->driver_private;
	uint32_t response[3];
	uintn_t flags;
	(void)private;
	(void)source;
	if(!peer)return -EAGAIN;
	if(length<sizeof(response))return 0;
	memcpy(response,data,sizeof(response));
	if(le32toh(response[0])||le32toh(response[1])!=1)return 0;
	flags=spinlock_lock_irqsave(&peer->lock);
	if(peer->pending&&le32toh(response[2])==peer->sequence)complete(&peer->done);
	spinlock_unlock_irqrestore(&peer->lock,flags);
	return 0;
}

void qcom_glink_ssr_notify(const char*name){
	struct{
		uint32_t version,command,sequence,name_length;
		char name[32];
	}message={0};
	if(!name||!name[0]||strlen(name)>=sizeof(message.name))return;
	message.name_length=htole32(strlen(name));
	strlcpy(message.name,name,sizeof(message.name));
	(void)mutex_lock_uninterruptible(&peers_lock);
	for(glink_ssr*peer=peers;peer;peer=peer->next){
		uintn_t flags=spinlock_lock_irqsave(&peer->lock);
		int result;
		peer->sequence++,peer->pending=true;
		completion_reinit(&peer->done);
		message.sequence=htole32(peer->sequence);
		spinlock_unlock_irqrestore(&peer->lock,flags);
		result=rpmsg_trysend(peer->endpoint,&message,sizeof(message));
		if(!result)result=wait_for_completion_timeout(&peer->done,1000);
		flags=spinlock_lock_irqsave(&peer->lock);
		peer->pending=false;
		spinlock_unlock_irqrestore(&peer->lock,flags);
		if(result)log_warn("cleanup of %s failed: %s",name,strerror(result));
	}
	mutex_unlock(&peers_lock);
}

static int glink_ssr_probe(rpmsg_device*rpdev){
	glink_ssr*peer=zalloc(sizeof(*peer));
	if(!peer)return ENOMEM;
	peer->endpoint=rpdev->endpoint;
	spinlock_init(&peer->lock);
	completion_init(&peer->done,"glink-ssr-done");
	(void)mutex_lock_uninterruptible(&peers_lock);
	rpdev->driver_private=peer;
	peer->next=peers,peers=peer;
	mutex_unlock(&peers_lock);
	return 0;
}

static void glink_ssr_remove(rpmsg_device*rpdev){
	glink_ssr*peer=rpdev->driver_private,**at;
	if(!peer)return;
	(void)mutex_lock_uninterruptible(&peers_lock);
	for(at=&peers;*at&&*at!=peer;at=&(*at)->next){}
	if(*at)*at=peer->next;
	rpdev->driver_private=NULL;
	mutex_unlock(&peers_lock);
	free(peer);
}

static rpmsg_driver glink_ssr_driver={
	.name="glink_ssr",.probe=glink_ssr_probe,.remove=glink_ssr_remove,
	.callback=glink_ssr_receive,
};

REGISTER_RPMSG_DRIVER(glink_ssr_driver);
