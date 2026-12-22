/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <kernel/net/socket.h>
#include <kernel/security/subject.h>
#include <linux/if_alg.h>
#include "mac-private.h"
#include "../../network/unix/unix-private.h"

static const char *socket_class(int family,int type)
{
	if(family==AF_UNIX)return type==SOCK_DGRAM?"unix_dgram_socket":"unix_stream_socket";
	if(family==AF_INET||family==AF_INET6)return type==SOCK_DGRAM?"udp_socket":type==SOCK_STREAM?"tcp_socket":"rawip_socket";
	if(family==AF_PACKET)return "packet_socket";
	if(family==AF_NETLINK)return "netlink_socket";
	if(family==AF_VSOCK)return "vsock_socket";
	if(family==AF_BLUETOOTH)return "bluetooth_socket";
	if(family==AF_ALG)return "alg_socket";
	return "socket";
}

static uint32_t socket_sid(const struct socket *socket)
{
	uint32_t *sid=security_blob_get(socket->security,SECURITY_BLOB_SOCKET,&mac_operations);
	return sid&&*sid?*sid:MAC_SID_UNLABELED;
}

static int socket_check(struct socket *socket,const char *permission)
{
	return mac_check(mac_task_sid(task_current()),socket_sid(socket),socket_class(socket->domain,socket->type),permission);
}

int mac_socket_alloc(struct socket *socket)
{
	struct mac_cred *cred=mac_task_cred(task_current());
	uint32_t *sid=security_blob_get(socket->security,SECURITY_BLOB_SOCKET,&mac_operations);
	if(sid)*sid=cred&&cred->sockcreate?cred->sockcreate:mac_task_sid(task_current());
	return 0;
}
int mac_socket_create(int family,int type,int protocol)
{
	(void)protocol;
	struct mac_cred *cred=mac_task_cred(task_current());
	uint32_t sid=cred&&cred->sockcreate?cred->sockcreate:mac_task_sid(task_current());
	return mac_check(mac_task_sid(task_current()),sid,socket_class(family,type),"create");
}
int mac_socket_post_create(struct socket *socket)
{
	if(socket->domain==AF_UNIX&&socket->private){
		unix_endpoint *endpoint=socket->private;
		security_identity_set(&endpoint->security,&mac_operations,socket_sid(socket));
	}
	return 0;
}
int mac_socket_bind(struct socket *socket,const struct socket_address *address) { (void)address;return socket_check(socket,"bind"); }
int mac_socket_connect(struct socket *socket,const struct socket_address *address) { (void)address;return socket_check(socket,"connect"); }
int mac_socket_listen(struct socket *socket,int backlog) { (void)backlog;return socket_check(socket,"listen"); }
int mac_socket_sendmsg(struct socket *socket,const struct socket_message *message) { (void)message;return socket_check(socket,"write"); }
int mac_socket_recvmsg(struct socket *socket,const struct socket_message *message) { (void)message;return socket_check(socket,"read"); }
int mac_socket_setsockopt(struct socket *socket,int level,int option) { (void)level;(void)option;return socket_check(socket,"setopt"); }
int mac_socket_accept(struct socket *socket,struct socket *child)
{
	int error=socket_check(socket,"accept");
	uint32_t *sid=security_blob_get(child->security,SECURITY_BLOB_SOCKET,&mac_operations);
	if(!error&&sid)*sid=socket_sid(socket);
	return error;
}
int mac_unix_stream_connect(struct socket *socket,const void *peer)
{
	const unix_endpoint *endpoint=peer;
	uint32_t sid=security_identity_value(&endpoint->security,&mac_operations);
	return mac_check(socket_sid(socket),sid?:MAC_SID_UNLABELED,"unix_stream_socket","connectto");
}
int mac_unix_may_send(struct socket *socket,const void *peer)
{
	const unix_endpoint *endpoint=peer;
	uint32_t sid=security_identity_value(&endpoint->security,&mac_operations);
	return mac_check(socket_sid(socket),sid?:MAC_SID_UNLABELED,"unix_dgram_socket","sendto");
}
int mac_getpeersec(struct socket *socket,void *value,size_t *size)
{
	if(socket->domain!=AF_UNIX||!socket->private)return ENOPROTOOPT;
	unix_endpoint *endpoint=socket->private;
	spinlock_lock(&endpoint->lock);
	uint32_t sid=security_identity_value(&endpoint->peer_security,&mac_operations);
	bool connected=endpoint->has_peer_credentials;
	spinlock_unlock(&endpoint->lock);
	return connected?mac_sid_to_context(sid?:MAC_SID_UNLABELED,value,size):ENOTCONN;
}
