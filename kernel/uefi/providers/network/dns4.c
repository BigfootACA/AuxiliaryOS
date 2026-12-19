#include "network-private.h"
#include "packet.h"
#include <kernel/net/random.h>
#include <kernel/time/timer.h>
#include <netinet/in.h>

#define DNS4_QUERY_MAX 272U
#define DNS4_REPLY_MAX 4096U
#define DNS4_RETRY_MAX 5U

typedef struct dns4_request {
	char name[254];
	uint8_t query[DNS4_QUERY_MAX];
	uint8_t response[DNS4_REPLY_MAX];
	size_t query_length;
	uint16_t xid;
	uint32_t attempts;
	uint32_t retries;
	uint32_t interval;
	uint64_t next_send;
} dns4_request;

static efi_status dns4_read(efi_domain *domain, void *data, uintn_t address,
			    size_t size)
{
	if (!address ||
	    !efi_provider_user_range(domain->mm, address, size, VM_READ) ||
	    mm_copy_from_user(domain->mm, data, address, size))
		return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status dns4_write(efi_domain *domain, uintn_t address,
			     const void *data, size_t size)
{
	if (!address ||
	    !efi_provider_user_range(domain->mm, address, size, VM_WRITE) ||
	    mm_copy_to_user(domain->mm, address, data, size))
		return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static void dns4_reset(efi_domain *domain, efi_net_child *child)
{
	efi_net_request_abort_all(domain, &child->rx_queue, EFI_ABORTED);
	if (child->file)
		file_unref(child->file);
	child->file = NULL;
	child->sock = NULL;
	child->configured = false;
	child->dns4_server = 0;
	memzero(&child->dns4_config, sizeof(child->dns4_config));
}

static efi_status dns4_configure(efi_domain *domain, efi_net_child *child,
				 uintn_t address)
{
	if (!address) {
		dns4_reset(domain, child);
		return EFI_SUCCESS;
	}
	if (child->configured)
		return EFI_ALREADY_STARTED;
	efi_dns4_config_data config;
	if (dns4_read(domain, &config, address, sizeof(config)) != EFI_SUCCESS)
		return EFI_INVALID_PARAMETER;
	if (config.use_default_setting > 1 || config.enable_dns_cache ||
	    config.dns_server_list_count > 1 ||
	    config.retry_count > DNS4_RETRY_MAX || config.retry_interval > 60)
		return EFI_UNSUPPORTED;
	if (config.protocol && config.protocol != IPPROTO_UDP)
		return EFI_UNSUPPORTED;
	if (config.local_port && config.local_port < 1024 &&
	    !efi_net_capable(child->nic->state, NS_CAP_NET_BIND_SERVICE))
		return EFI_ACCESS_DENIED;
	efi_ipv4_address server;
	if (config.dns_server_list_count) {
		if (dns4_read(domain, &server, (uintn_t)config.dns_server_list,
			      sizeof(server)) != EFI_SUCCESS)
			return EFI_INVALID_PARAMETER;
	} else {
		if (config.dns_server_list)
			return EFI_INVALID_PARAMETER;
		if (child->nic->dns_count)
			server = child->nic->dns[0];
		else if (!efi_net_dhcp4_dns(child->nic, &server))
			return EFI_NO_MAPPING;
	}
	if (!server.Addr[0] || server.Addr[0] >= 224)
		return EFI_INVALID_PARAMETER;
	int result = socket_create_file(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK,
					IPPROTO_UDP, &child->file);
	if (result)
		return efi_net_errno(result);
	child->sock = socket_from_file(child->file);
	result = efi_net_ifindex_socket(child->sock, child->nic->ifindex);
	if (result)
		goto fail;
	struct sockaddr_in local = { .sin_family = AF_INET,
				     .sin_port = htons(config.local_port) };
	if (!config.use_default_setting)
		memcpy(&local.sin_addr.s_addr, config.station_ip.Addr, 4);
	socket_address bind_address = { .length = sizeof(local) };
	memcpy(bind_address.data, &local, sizeof(local));
	result = socket_bind(child->sock, &bind_address);
	if (result)
		goto fail;
	memcpy(&child->dns4_server, server.Addr, 4);
	config.dns_server_list = NULL;
	child->dns4_config = config;
	child->configured = true;
	return EFI_SUCCESS;
fail:
	dns4_reset(domain, child);
	return efi_net_errno(result);
}

static efi_status dns4_mode(efi_domain *domain, efi_net_child *child,
			    uintn_t address)
{
	if (!address ||
	    !efi_provider_user_range(domain->mm, address,
				     sizeof(efi_dns4_mode_data), VM_WRITE))
		return EFI_INVALID_PARAMETER;
	efi_dns4_mode_data mode = { .config = child->dns4_config };
	uintn_t configured = 0, common = 0;
	efi_status status = EFI_SUCCESS;
	if (child->configured) {
		status = efi_domain_allocate_pool(domain, efi_bs_data, 4,
						  &common);
		if (status != EFI_SUCCESS)
			return status;
		if (dns4_write(domain, common, &child->dns4_server, 4) !=
		    EFI_SUCCESS)
			goto invalid;
		mode.server_count = 1;
		mode.server_list = (void *)common;
		if (mode.config.dns_server_list_count) {
			status = efi_domain_allocate_pool(domain, efi_bs_data,
							  4, &configured);
			if (status != EFI_SUCCESS)
				goto out;
			if (dns4_write(domain, configured, &child->dns4_server,
				       4) != EFI_SUCCESS)
				goto invalid;
			mode.config.dns_server_list = (void *)configured;
		}
	}
	if (dns4_write(domain, address, &mode, sizeof(mode)) != EFI_SUCCESS)
		goto invalid;
	return EFI_SUCCESS;
invalid:
	status = EFI_INVALID_PARAMETER;
out:
	if (configured)
		(void)efi_domain_free_pool(domain, configured);
	if (common)
		(void)efi_domain_free_pool(domain, common);
	return status;
}

static efi_status dns4_deliver(efi_domain *domain, efi_net_request *request,
			       const uint8_t address[4])
{
	uintn_t list = 0, data = 0;
	efi_status status =
		efi_domain_allocate_pool(domain, efi_bs_data, 4, &list);
	if (status != EFI_SUCCESS)
		return status;
	status = efi_domain_allocate_pool(
		domain, efi_bs_data, sizeof(efi_dns4_host_to_addr_data), &data);
	if (status != EFI_SUCCESS)
		goto fail;
	efi_dns4_host_to_addr_data response = { .ip_count = 1,
						.ip_list = (void *)list };
	if (dns4_write(domain, list, address, 4) != EFI_SUCCESS ||
	    dns4_write(domain, data, &response, sizeof(response)) !=
		    EFI_SUCCESS ||
	    dns4_write(domain,
		       request->token +
			       offsetof(efi_dns4_completion_token, response),
		       &data, sizeof(data)) != EFI_SUCCESS) {
		status = EFI_INVALID_PARAMETER;
		goto fail;
	}
	return EFI_SUCCESS;
fail:
	if (data)
		(void)efi_domain_free_pool(domain, data);
	(void)efi_domain_free_pool(domain, list);
	return status;
}

static void dns4_try(efi_domain *domain, efi_net_child *child)
{
	efi_net_request *request = efi_net_request_head(&child->rx_queue);
	if (!request || !child->sock)
		return;
	dns4_request *query = request->scratch;
	uint64_t now = timer_read_milliseconds();
	if (now >= query->next_send) {
		if (query->attempts > query->retries) {
			efi_net_request_complete(domain, request, EFI_TIMEOUT);
			return;
		}
		struct sockaddr_in remote = {
			.sin_family = AF_INET,
			.sin_port = htons(53),
			.sin_addr = { .s_addr = child->dns4_server }
		};
		socket_address destination = { .length = sizeof(remote) };
		memcpy(destination.data, &remote, sizeof(remote));
		socket_iovec iov = { .base = (uintn_t)query->query,
				     .length = query->query_length };
		socket_message message = { .iov = &iov,
					   .iov_count = 1,
					   .length = query->query_length,
					   .name = destination,
					   .has_name = true,
					   .flags = MSG_DONTWAIT |
						    MSG_NOSIGNAL };
		size_t sent = 0;
		int result = socket_sendmsg(child->sock, &message, &sent);
		if (result && result != EAGAIN && result != EINTR) {
			efi_net_request_complete(domain, request,
						 efi_net_errno(result));
			return;
		}
		if (!result && sent != query->query_length) {
			efi_net_request_complete(domain, request,
						 EFI_DEVICE_ERROR);
			return;
		}
		if (!result) {
			query->attempts++;
			query->next_send = timer_deadline(
				now, (uint64_t)query->interval * 1000);
		}
	}
	socket_iovec iov = { .base = (uintn_t)query->response,
			     .length = sizeof(query->response) };
	socket_message message = { .iov = &iov,
				   .iov_count = 1,
				   .length = sizeof(query->response),
				   .has_name = true,
				   .flags = MSG_DONTWAIT };
	size_t received = 0;
	int result = socket_recvmsg(child->sock, &message, &received);
	if (result && result != EAGAIN && result != EINTR) {
		efi_net_request_complete(domain, request,
					 efi_net_errno(result));
		return;
	}
	if (!result && !(message.result_flags & MSG_TRUNC) &&
	    received <= sizeof(query->response) &&
	    message.name.length >= sizeof(struct sockaddr_in)) {
		const struct sockaddr_in *source =
			(const void *)message.name.data;
		uint8_t address[4];
		if (source->sin_family == AF_INET &&
		    source->sin_port == htons(53) &&
		    source->sin_addr.s_addr == child->dns4_server) {
			int parsed = efi_net_dns_parse(query->response,
						       received, query->xid,
						       query->name, address);
			if (parsed == EFI_NET_DNS_NOT_FOUND) {
				efi_net_request_complete(domain, request,
							 EFI_NOT_FOUND);
				return;
			}
			if (parsed == EFI_NET_DNS_ANSWER) {
				efi_status status =
					dns4_deliver(domain, request, address);
				efi_net_request_complete(domain, request,
							 status);
				return;
			}
		}
	}
	request->retry = true;
}

static efi_status dns4_lookup(efi_domain *domain, efi_net_child *child,
			      const uint64_t *args)
{
	if (!child->configured)
		return EFI_NOT_STARTED;
	if (efi_net_request_pending(&child->rx_queue))
		return EFI_NOT_READY;
	efi_dns4_completion_token token;
	if (!args[1] ||
	    dns4_read(domain, &token, args[2], sizeof(token)) != EFI_SUCCESS ||
	    !token.event ||
	    !efi_provider_user_range(domain->mm, args[2], sizeof(token),
				     VM_WRITE))
		return EFI_INVALID_PARAMETER;
	dns4_request *query = zalloc(sizeof(*query));
	if (!query)
		return EFI_OUT_OF_RESOURCES;
	efi_status status = EFI_INVALID_PARAMETER;
	size_t index;
	for (index = 0; index < sizeof(query->name); index++) {
		char16 character;
		if (args[1] > UINTN_MAX - index * sizeof(character) ||
		    dns4_read(domain, &character,
			      args[1] + index * sizeof(character),
			      sizeof(character)) != EFI_SUCCESS)
			goto fail;
		if (!character)
			break;
		if (character > 127)
			goto fail;
		query->name[index] = (char)character;
	}
	if (index == sizeof(query->name))
		goto fail;
	query->xid = (uint16_t)net_random_u32();
	if (!efi_net_dns_build(query->query, sizeof(query->query), query->xid,
			       query->name, &query->query_length))
		goto fail;
	query->retries = token.retry_count ? token.retry_count :
					     child->dns4_config.retry_count;
	query->interval = token.retry_interval ?
				  token.retry_interval :
				  child->dns4_config.retry_interval;
	if (query->retries > DNS4_RETRY_MAX || query->interval > 60)
		goto fail;
	if (query->interval < 2)
		query->interval = 2;
	uintn_t response = 0;
	efi_status pending = EFI_NOT_READY;
	efi_net_request *request = NULL;
	status = efi_net_request_begin(domain, &child->rx_queue,
				       EFI_NET_REQUEST_RECEIVE, args[2], 0, 0,
				       0, &request);
	if (status != EFI_SUCCESS)
		goto fail;
	request->scratch = query;
	request->retry = true;
	if (dns4_write(domain,
		       args[2] + offsetof(efi_dns4_completion_token, response),
		       &response, sizeof(response)) != EFI_SUCCESS ||
	    dns4_write(domain,
		       args[2] + offsetof(efi_dns4_completion_token, status),
		       &pending, sizeof(pending)) != EFI_SUCCESS) {
		(void)dns4_write(domain, args[2], &token, sizeof(token));
		list_obj_strip(&child->rx_queue.pending, &request->node);
		if (request->event)
			efi_event_release(domain, request->event);
		free(request);
		free(query);
		return EFI_INVALID_PARAMETER;
	}
	efi_net_request_publish(request);
	dns4_try(domain, child);
	return EFI_SUCCESS;
fail:
	free(query);
	return status;
}

efi_status efi_net_dns4(efi_domain *domain, efi_net_child *child,
			unsigned method, const uint64_t *args)
{
	if (child->kind != EFI_NET_CHILD_DNS4 || args[0] != child->backing)
		return EFI_INVALID_PARAMETER;
	switch (method) {
	case EFI_NET_DNS4_GET_MODE_DATA:
		return dns4_mode(domain, child, args[1]);
	case EFI_NET_DNS4_CONFIGURE:
		return dns4_configure(domain, child, args[1]);
	case EFI_NET_DNS4_HOST_NAME_TO_IP:
		return dns4_lookup(domain, child, args);
	case EFI_NET_DNS4_POLL:
		if (!child->configured)
			return EFI_NOT_STARTED;
		dns4_try(domain, child);
		return EFI_SUCCESS;
	case EFI_NET_DNS4_CANCEL:
		if (!child->configured)
			return EFI_NOT_STARTED;
		if (!args[1]) {
			efi_net_request_abort_all(domain, &child->rx_queue,
						  EFI_ABORTED);
			return EFI_SUCCESS;
		}
		if (efi_net_request_head(&child->rx_queue) &&
		    efi_net_request_head(&child->rx_queue)->token == args[1]) {
			efi_net_request_complete(
				domain, efi_net_request_head(&child->rx_queue),
				EFI_ABORTED);
			return EFI_SUCCESS;
		}
		return EFI_NOT_FOUND;
	default:
		return EFI_UNSUPPORTED;
	}
}

void efi_net_dns4_pump(efi_net_child *child)
{
	dns4_try(child->nic->state->domain, child);
}
