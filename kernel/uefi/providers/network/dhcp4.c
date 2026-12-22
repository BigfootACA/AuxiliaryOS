#include "network-private.h"
#include <linux/if_packet.h>
#include <linux/if_ether.h>
#include <kernel/core/log.h>
#include <kernel/net/random.h>
#include <kernel/time/timer.h>
#include <netinet/in.h>

#define DHCP4_STOPPED 0U
#define DHCP4_INIT 1U
#define DHCP4_SELECTING 2U
#define DHCP4_REQUESTING 3U
#define DHCP4_BOUND 4U
#define DHCP4_RENEWING 5U
#define DHCP4_REBINDING 6U
#define DHCP4_ATTEMPTS 4U
#define DHCP4_RETRY_MS 4000U
#define DHCP4_RX_FRAME_BUDGET 32U

static void dhcp4_pump_unlocked(efi_net_child *child);
static void dhcp4_tx_finish(efi_domain *domain, efi_net_child *child,
				    efi_status status);

static efi_status dhcp4_async_wake(efi_domain *domain, efi_net_child *child)
{
	int result = efi_net_worker_start(child->nic->state);
	if (!result) {
		efi_net_wake(child->nic->state);
		return EFI_SUCCESS;
	}
	if (child->dhcp4_tx_token) {
		dhcp4_tx_finish(domain, child, efi_net_errno(result));
		return efi_net_errno(result);
	}
	if (child->dhcp4_event) {
		(void)efi_event_signal_pin(domain, child->dhcp4_event);
		efi_event_release(domain, child->dhcp4_event);
		child->dhcp4_event = NULL;
	}
	if (child->file)
		file_unref(child->file);
	child->file = NULL;
	child->sock = NULL;
	child->dhcp4_state = DHCP4_INIT;
	child->dhcp4_sync = false;
	return efi_net_errno(result);
}

static bool dhcp4_checksum_validated(const socket_message *message,
					     const uint8_t *control)
{
	const struct cmsghdr *header;
	const struct tpacket_auxdata *aux;
	if (!message || !control || message->control_length <
	    CMSG_LEN(sizeof(*aux)))
		return false;
	header = (const struct cmsghdr *)control;
	if (header->cmsg_level != SOL_PACKET ||
	    header->cmsg_type != PACKET_AUXDATA)
		return false;
	aux = (const struct tpacket_auxdata *)(control + CMSG_ALIGN(
		sizeof(*header)));
	return aux->tp_status & (TP_STATUS_CSUM_VALID | TP_STATUS_CSUMNOTREADY);
}

#ifdef CONFIG_SELFTEST
static void (*dhcp4_sync_wait_hook)(efi_net_child *child);
void efi_net_test_set_dhcp4_sync_wait_hook(
	void (*hook)(efi_net_child *child)
)
{
	__atomic_store_n(&dhcp4_sync_wait_hook, hook, __ATOMIC_RELEASE);
}

static void *(*dhcp4_packet_alloc_hook)(size_t);
static void (*dhcp4_packet_free_hook)(void *);
void efi_net_test_set_dhcp4_packet_hook(
	void *(*alloc_hook)(size_t), void (*free_hook)(void *)
)
{
	__atomic_store_n(&dhcp4_packet_alloc_hook, alloc_hook, __ATOMIC_RELEASE);
	__atomic_store_n(&dhcp4_packet_free_hook, free_hook, __ATOMIC_RELEASE);
}
#endif

static void dhcp4_sync_wait(efi_net_child *child)
{
	efi_net_state *state = child->nic->state;
	bool unlock = true;
	if (unlock)
		mutex_unlock(&state->lock);
#ifdef CONFIG_SELFTEST
	void (*hook)(efi_net_child *child) =
		__atomic_load_n(&dhcp4_sync_wait_hook, __ATOMIC_ACQUIRE);
	if (hook)
		hook(child);
	else
		task_msleep(EFI_NET_WORKER_IDLE_MS);
#else
	task_msleep(EFI_NET_WORKER_IDLE_MS);
#endif
	if (unlock)
		mutex_lock_uninterruptible(&state->lock);
}

static efi_status dhcp4_read(efi_domain *domain, void *data, uintn_t address,
			     size_t size)
{
	if (!address ||
	    !efi_provider_user_range(domain->mm, address, size, VM_READ) ||
	    mm_copy_from_user(domain->mm, data, address, size))
		return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status dhcp4_write(efi_domain *domain, uintn_t address,
			      const void *data, size_t size)
{
	if (!address ||
	    !efi_provider_user_range(domain->mm, address, size, VM_WRITE) ||
	    mm_copy_to_user(domain->mm, address, data, size))
		return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static void dhcp4_clear_lease(efi_net_child *child)
{
	memzero(&child->dhcp4_lease, sizeof(child->dhcp4_lease));
	child->dhcp4_reply_length = 0;
	child->dhcp4_expiry = 0;
	child->dhcp4_renew_at = 0;
	child->dhcp4_rebind_at = 0;
	child->dhcp4_server_mac_valid = false;
	memzero(child->dhcp4_server_mac, sizeof(child->dhcp4_server_mac));
}

static uint64_t dhcp4_retry_delay(uint32_t attempts)
{
	return DHCP4_RETRY_MS << MIN(attempts, 2U);
}

bool efi_net_dhcp4_dns(efi_net_nic *nic, efi_ipv4_address *server)
{
	list *entry;

	for (entry = list_first(nic->children); entry;
	     entry = list_next(entry)) {
		container_val(child, entry, efi_net_child, node);
		if (child->kind != EFI_NET_CHILD_DHCP4 ||
		    (child->dhcp4_state != DHCP4_BOUND &&
		     child->dhcp4_state != DHCP4_RENEWING &&
		     child->dhcp4_state != DHCP4_REBINDING))
			continue;
		if (child->dhcp4_expiry &&
		    timer_read_milliseconds() >= child->dhcp4_expiry) {
			efi_net_dhcp4_pump(child);
			continue;
		}
		if (!child->dhcp4_lease.dns[0])
			continue;
		memcpy(server->Addr, child->dhcp4_lease.dns, 4);
		return true;
	}
	return false;
}

void efi_net_dhcp4_abort(efi_domain *domain, efi_net_child *child)
{
	if (child->dhcp4_tx_token) {
		efi_status status = EFI_ABORTED;
		(void)dhcp4_write(
			domain,
			child->dhcp4_tx_token +
				offsetof(efi_dhcp4_transmit_receive_token,
					 status),
			&status, sizeof(status));
		if (child->dhcp4_tx_reply)
			(void)efi_domain_free_pool(domain,
						   child->dhcp4_tx_reply);
		child->dhcp4_tx_reply = 0;
		if (child->dhcp4_tx_event) {
			(void)efi_event_signal_pin(domain, child->dhcp4_tx_event);
			efi_event_release(domain, child->dhcp4_tx_event);
		}
		child->dhcp4_tx_event = NULL;
		child->dhcp4_tx_token = 0;
	}
	if (child->dhcp4_event) {
		(void)efi_event_signal_pin(domain, child->dhcp4_event);
		efi_event_release(domain, child->dhcp4_event);
		child->dhcp4_event = NULL;
	}
	if (child->file)
		file_unref(child->file);
	child->file = NULL;
	child->sock = NULL;
	child->dhcp4_state = DHCP4_STOPPED;
	child->configured = false;
	memzero(&child->dhcp4_config, sizeof(child->dhcp4_config));
	dhcp4_clear_lease(child);
}

static efi_status dhcp4_configure(efi_domain *domain, efi_net_child *child,
				  uintn_t address)
{
	if (!address) {
		efi_net_dhcp4_abort(domain, child);
		return EFI_SUCCESS;
	}
	if (child->dhcp4_event || child->dhcp4_tx_token || child->dhcp4_sync)
		return EFI_ACCESS_DENIED;
	if (!efi_net_capable(child->nic->state, NS_CAP_NET_RAW))
		return EFI_ACCESS_DENIED;
	efi_dhcp4_config_data config;
	if (dhcp4_read(domain, &config, address, sizeof(config)) != EFI_SUCCESS)
		return EFI_INVALID_PARAMETER;
	if (config.discover_try_count || config.request_try_count ||
	    config.discover_timeout || config.request_timeout ||
	    config.callback || config.callback_context || config.option_count ||
	    config.option_list || config.client_address.Addr[0] ||
	    config.client_address.Addr[1] || config.client_address.Addr[2] ||
	    config.client_address.Addr[3])
		return EFI_UNSUPPORTED;
	list *entry;

	for (entry = list_first(child->nic->children); entry;
	     entry = list_next(entry)) {
		container_val(other, entry, efi_net_child, node);
		if (other != child && other->kind == EFI_NET_CHILD_DHCP4 &&
		    other->configured)
			return EFI_ACCESS_DENIED;
	}
	dhcp4_clear_lease(child);
	child->dhcp4_config = config;
	child->configured = true;
	child->dhcp4_state = DHCP4_INIT;
	return EFI_SUCCESS;
}

static efi_status dhcp4_mode(efi_domain *domain, efi_net_child *child,
			     uintn_t address)
{
	if (child->dhcp4_expiry &&
	    timer_read_milliseconds() >= child->dhcp4_expiry)
		efi_net_dhcp4_pump(child);
	efi_dhcp4_mode_data mode = { .state = child->dhcp4_state,
				     .config_data = child->dhcp4_config };
	memcpy(mode.client_mac_address.Addr, child->nic->mac, ETH_ALEN);
	memcpy(mode.client_address.Addr, child->dhcp4_lease.address, 4);
	memcpy(mode.server_address.Addr, child->dhcp4_lease.server, 4);
	memcpy(mode.router_address.Addr, child->dhcp4_lease.router, 4);
	memcpy(mode.subnet_mask.Addr, child->dhcp4_lease.mask, 4);
	if (child->dhcp4_state == DHCP4_BOUND)
		mode.lease_time = child->dhcp4_lease.lease_seconds ?: 604800U;
	uintn_t packet = 0;
	if (child->dhcp4_reply_length) {
		efi_status status = efi_domain_allocate_pool(
			domain, efi_bs_data,
			sizeof(efi_dhcp4_packet) + child->dhcp4_reply_length,
			&packet);
		if (status != EFI_SUCCESS)
			return status;
		efi_dhcp4_packet header = {
			.size = sizeof(header) + child->dhcp4_reply_length,
			.length = child->dhcp4_reply_length
		};
		if (dhcp4_write(domain, packet, &header, sizeof(header)) !=
			    EFI_SUCCESS ||
		    dhcp4_write(domain, packet + sizeof(header),
				child->dhcp4_reply_packet,
				child->dhcp4_reply_length) != EFI_SUCCESS) {
			(void)efi_domain_free_pool(domain, packet);
			return EFI_INVALID_PARAMETER;
		}
		mode.reply_packet = (void *)packet;
	}
	efi_status status = dhcp4_write(domain, address, &mode, sizeof(mode));
	if (status != EFI_SUCCESS && packet)
		(void)efi_domain_free_pool(domain, packet);
	return status;
}

static void dhcp4_complete(efi_domain *domain, efi_net_child *child, bool bound)
{
	bool renewing = child->dhcp4_state == DHCP4_RENEWING ||
			child->dhcp4_state == DHCP4_REBINDING;
	bool retain = renewing && child->dhcp4_lease.address[0] &&
		      (!child->dhcp4_expiry ||
		       timer_read_milliseconds() < child->dhcp4_expiry);
	if (!bound && retain)
		child->dhcp4_renew_at = timer_deadline(
			timer_read_milliseconds(),
			dhcp4_retry_delay(child->dhcp4_attempts));
	child->dhcp4_result = bound ? EFI_SUCCESS : EFI_TIMEOUT;
	child->dhcp4_state = (bound || retain) ? DHCP4_BOUND : DHCP4_INIT;
	if (!bound && !retain)
		dhcp4_clear_lease(child);
	if (child->file)
		file_unref(child->file);
	child->file = NULL;
	child->sock = NULL;
	if (child->dhcp4_event) {
		(void)efi_event_signal_pin(domain, child->dhcp4_event);
		efi_event_release(domain, child->dhcp4_event);
		child->dhcp4_event = NULL;
	}
}

static void dhcp4_send(efi_domain *domain, efi_net_child *child)
{
	uint8_t packet[300], frame[EFI_NET_FRAME_MAX];
	uint8_t source_ip[4] = { 0 }, destination_ip[4];
	uint8_t destination_mac[ETH_ALEN];
	size_t length = 0, frame_length = 0, sent = 0;
	uint8_t type = child->dhcp4_state == DHCP4_SELECTING ? 1 : 3;
	bool renewing = child->dhcp4_state == DHCP4_RENEWING ||
			child->dhcp4_state == DHCP4_REBINDING;
	bool unicast = child->dhcp4_state == DHCP4_RENEWING &&
			child->dhcp4_server_mac_valid;
	bool built = renewing ?
		efi_net_dhcp_build_lease(packet, sizeof(packet), child->dhcp4_xid,
					 child->nic->mac, 3,
					 child->dhcp4_lease.address,
					 child->dhcp4_lease.server,
					 child->dhcp4_state == DHCP4_REBINDING,
					 &length) :
		efi_net_dhcp_build(packet, sizeof(packet), child->dhcp4_xid,
					   child->nic->mac, type,
					   child->dhcp4_lease.address,
					   child->dhcp4_lease.server, &length);
	if (!built) {
		dhcp4_complete(domain, child, false);
		return;
	}
	memset(destination_ip, 255, sizeof(destination_ip));
	memset(destination_mac, 255, sizeof(destination_mac));
	if (unicast) {
		memcpy(source_ip, child->dhcp4_lease.address, 4);
		memcpy(destination_ip, child->dhcp4_lease.server, 4);
		memcpy(destination_mac, child->dhcp4_server_mac, ETH_ALEN);
	}
	if (!efi_net_dhcp_frame_build(frame, sizeof(frame), child->nic->mac,
				      destination_mac, source_ip, destination_ip,
				      68, 67, packet, length, &frame_length)) {
		dhcp4_complete(domain, child, false);
		return;
	}
	struct sockaddr_ll remote = { .sll_family = AF_PACKET,
					 .sll_protocol = htons(ETH_P_IP),
					 .sll_ifindex = (int)child->nic->ifindex,
					 .sll_halen = ETH_ALEN };
	memcpy(remote.sll_addr, destination_mac, ETH_ALEN);
	socket_address destination = { .length = sizeof(remote) };
	memcpy(destination.data, &remote, sizeof(remote));
	socket_iovec iov = { .base = (uintn_t)frame, .length = frame_length };
	socket_message message = { .iov = &iov, .iov_count = 1,
				   .length = frame_length, .name = destination,
				   .has_name = true,
				   .flags = MSG_DONTWAIT | MSG_NOSIGNAL };
	int result = socket_sendmsg(child->sock, &message, &sent);
	if (result && result != EAGAIN && result != EINTR) {
		dhcp4_complete(domain, child, false);
		return;
	}
	if (!result && sent != frame_length) {
		dhcp4_complete(domain, child, false);
		return;
	}
	if (!result)
		child->dhcp4_attempts++;
	child->dhcp4_retry_at = timer_deadline(timer_read_milliseconds(),
					       result ? 10 : DHCP4_RETRY_MS);
}

static int dhcp4_open(efi_net_child *child)
{
#ifdef CONFIG_SELFTEST
	if (child->test_dhcp4_socket) {
		child->sock = child->test_dhcp4_socket;
		return 0;
	}
#endif
	if (!efi_net_capable(child->nic->state, NS_CAP_NET_RAW))
		return EACCES;
	int result = socket_create_file(AF_PACKET, SOCK_RAW | SOCK_NONBLOCK,
					  htons(ETH_P_IP), &child->file);
	if (result)
		goto fail;
	child->sock = socket_from_file(child->file);
	result = efi_net_ifindex_socket(child->sock, child->nic->ifindex);
	if (result)
		goto fail;
	int ignore_outgoing = 1;
	socket_buffer option = { .address = (uintn_t)&ignore_outgoing,
				 .length = sizeof(ignore_outgoing) };
	result = socket_setsockopt(child->sock, SOL_PACKET,
				   PACKET_IGNORE_OUTGOING, &option);
	if (result)
		goto fail;
	int auxdata = 1;
	option = (socket_buffer){.address=(uintn_t)&auxdata,
					.length=sizeof(auxdata)};
	result = socket_setsockopt(child->sock, SOL_PACKET,
				   PACKET_AUXDATA, &option);
	if (result)
		goto fail;
	struct sockaddr_ll local = { .sll_family = AF_PACKET,
					 .sll_protocol = htons(ETH_P_IP),
					 .sll_ifindex = (int)child->nic->ifindex };
	socket_address bind_address = { .length = sizeof(local) };
	memcpy(bind_address.data, &local, sizeof(local));
	result = socket_bind(child->sock, &bind_address);
	if (result)
		goto fail;
	return 0;
fail:
	if (child->file)
		file_unref(child->file);
	child->file = NULL;
	child->sock = NULL;
	return result;
}

static efi_status dhcp4_renew(efi_domain *domain, efi_net_child *child,
			      bool rebind, uintn_t event_handle)
{
	efi_domain_event *event = NULL;

	if (!child->configured)
		return EFI_NOT_STARTED;
	if (child->dhcp4_tx_token)
		return EFI_ACCESS_DENIED;
	if (child->dhcp4_state != DHCP4_BOUND)
		return EFI_ACCESS_DENIED;
	if (child->dhcp4_expiry &&
	    timer_read_milliseconds() >= child->dhcp4_expiry) {
		dhcp4_clear_lease(child);
		child->dhcp4_state = DHCP4_INIT;
		return EFI_ACCESS_DENIED;
	}
	if (event_handle) {
		efi_status status = efi_event_pin(domain, event_handle, &event);
		if (status != EFI_SUCCESS)
			return status;
	}
	int result = dhcp4_open(child);
	if (result) {
		if (event)
			efi_event_release(domain, event);
		return efi_net_errno(result);
	}
	child->dhcp4_xid = net_random_u32();
	child->dhcp4_attempts = 0;
	child->dhcp4_retry_at = 0;
	child->dhcp4_result = EFI_NOT_READY;
	child->dhcp4_event = event;
	child->dhcp4_state = rebind ? DHCP4_REBINDING : DHCP4_RENEWING;
	child->dhcp4_sync = !event;
	if (event) {
		return dhcp4_async_wake(domain, child);
	}
	while (child->dhcp4_state == DHCP4_RENEWING ||
	       child->dhcp4_state == DHCP4_REBINDING) {
		if (child->dhcp4_retry_at &&
		    timer_read_milliseconds() >= child->dhcp4_retry_at &&
		    child->dhcp4_attempts >= DHCP4_ATTEMPTS) {
			dhcp4_complete(domain, child, false);
			break;
		}
		if (!efi_event_live(domain)) {
			dhcp4_complete(domain, child, false);
			child->dhcp4_sync = false;
			return EFI_ABORTED;
		}
		dhcp4_pump_unlocked(child);
		if (child->dhcp4_state == DHCP4_RENEWING ||
		    child->dhcp4_state == DHCP4_REBINDING)
			dhcp4_sync_wait(child);
	}
	child->dhcp4_sync = false;
	return child->dhcp4_result;
}

static efi_status dhcp4_release(efi_domain *domain, efi_net_child *child)
{
	if (!child->configured)
		return EFI_NOT_STARTED;
	if (child->dhcp4_state != DHCP4_BOUND || child->dhcp4_tx_token)
		return EFI_ACCESS_DENIED;
	if (child->dhcp4_expiry &&
	    timer_read_milliseconds() >= child->dhcp4_expiry) {
		dhcp4_clear_lease(child);
		child->dhcp4_state = DHCP4_INIT;
		return EFI_ACCESS_DENIED;
	}
	int result = dhcp4_open(child);
	if (result)
		return efi_net_errno(result);
	uint8_t packet[300], frame[EFI_NET_FRAME_MAX];
	uint8_t destination_ip[4], destination_mac[ETH_ALEN];
	size_t length = 0, frame_length = 0, sent = 0;
	memcpy(destination_ip, child->dhcp4_lease.server, 4);
	memset(destination_mac, 255, sizeof(destination_mac));
	if (child->dhcp4_server_mac_valid)
		memcpy(destination_mac, child->dhcp4_server_mac, ETH_ALEN);
	if (!efi_net_dhcp_build_lease(
		    packet, sizeof(packet), net_random_u32(), child->nic->mac,
		    7, child->dhcp4_lease.address, child->dhcp4_lease.server,
		    false, &length) ||
	    !efi_net_dhcp_frame_build(frame, sizeof(frame), child->nic->mac,
				       destination_mac, child->dhcp4_lease.address,
				       destination_ip, 68, 67, packet, length,
				       &frame_length)) {
		file_unref(child->file);
		child->file = NULL;
		child->sock = NULL;
		return EFI_DEVICE_ERROR;
	}
	struct sockaddr_ll remote = { .sll_family = AF_PACKET,
					 .sll_protocol = htons(ETH_P_IP),
					 .sll_ifindex = (int)child->nic->ifindex,
					 .sll_halen = ETH_ALEN };
	memcpy(remote.sll_addr, destination_mac, ETH_ALEN);
	socket_address destination = { .length = sizeof(remote) };
	memcpy(destination.data, &remote, sizeof(remote));
	socket_iovec iov = { .base = (uintn_t)frame, .length = frame_length };
	socket_message message = { .iov = &iov, .iov_count = 1,
				   .length = frame_length, .name = destination,
				   .has_name = true, .flags = MSG_DONTWAIT | MSG_NOSIGNAL };
	result = socket_sendmsg(child->sock, &message, &sent);
	file_unref(child->file);
	child->file = NULL;
	child->sock = NULL;
	if (result)
		return efi_net_errno(result);
	if (sent != frame_length)
		return EFI_DEVICE_ERROR;
	dhcp4_clear_lease(child);
	child->dhcp4_state = DHCP4_INIT;
	(void)domain;
	return EFI_SUCCESS;
}

static efi_status dhcp4_start(efi_domain *domain, efi_net_child *child,
			      uintn_t event_handle)
{
	if (!child->configured)
		return EFI_NOT_STARTED;
	if (child->dhcp4_tx_token)
		return EFI_ACCESS_DENIED;
	if (child->dhcp4_state != DHCP4_INIT)
		return EFI_ALREADY_STARTED;
	efi_domain_event *event = NULL;
	if (event_handle) {
		efi_status status = efi_event_pin(domain, event_handle, &event);
		if (status != EFI_SUCCESS)
			return status;
	}
	int result = dhcp4_open(child);
	if (result) {
		if (event)
			efi_event_release(domain, event);
		return efi_net_errno(result);
	}
	dhcp4_clear_lease(child);
	child->dhcp4_xid = net_random_u32();
	child->dhcp4_attempts = 0;
	child->dhcp4_retry_at = 0;
	child->dhcp4_result = EFI_NOT_READY;
	child->dhcp4_event = event;
	child->dhcp4_state = DHCP4_SELECTING;
	child->dhcp4_sync = !event;
	if (event) {
		return dhcp4_async_wake(domain, child);
	}
	while (child->dhcp4_state == DHCP4_SELECTING ||
	       child->dhcp4_state == DHCP4_REQUESTING) {
		if (child->dhcp4_retry_at &&
		    timer_read_milliseconds() >= child->dhcp4_retry_at &&
		    child->dhcp4_attempts >= DHCP4_ATTEMPTS) {
			dhcp4_complete(domain, child, false);
			break;
		}
		if (!efi_event_live(domain)) {
			dhcp4_complete(domain, child, false);
			child->dhcp4_sync = false;
			return EFI_ABORTED;
		}
		dhcp4_pump_unlocked(child);
		if (child->dhcp4_state == DHCP4_SELECTING ||
		    child->dhcp4_state == DHCP4_REQUESTING)
			dhcp4_sync_wait(child);
	}
	child->dhcp4_sync = false;
	return child->dhcp4_result;
}

static efi_status dhcp4_build(efi_domain *domain, const uint64_t *args)
{
	if (args[2] > 255 || args[4] > 255 || !args[6] ||
	    !efi_provider_user_range(domain->mm, args[6], sizeof(uintn_t),
				     VM_WRITE))
		return EFI_INVALID_PARAMETER;
	efi_dhcp4_packet header;
	if (dhcp4_read(domain, &header, args[1], sizeof(header)) !=
		    EFI_SUCCESS ||
	    header.length < 241 || header.length > 4096 ||
	    header.size < sizeof(header) + header.length ||
	    args[1] > UINTN_MAX - sizeof(header))
		return EFI_INVALID_PARAMETER;
	uint8_t *seed = malloc(header.length), *output = malloc(4096);
	if (!seed || !output) {
		free(seed);
		free(output);
		return EFI_OUT_OF_RESOURCES;
	}
	efi_status status = EFI_INVALID_PARAMETER;
	if (dhcp4_read(domain, seed, args[1] + sizeof(header), header.length) !=
		    EFI_SUCCESS ||
	    seed[236] != 99 || seed[237] != 130 || seed[238] != 83 ||
	    seed[239] != 99)
		goto done;
	bool deleted[256] = { 0 }, appended[256] = { 0 };
	if (args[2]) {
		uint8_t values[255];
		if (dhcp4_read(domain, values, args[3], args[2]) != EFI_SUCCESS)
			goto done;
		for (size_t index = 0; index < args[2]; index++)
			deleted[values[index]] = true;
	}
	size_t used = 240;
	memcpy(output, seed, used);
	for (size_t index = 0; index < args[4]; index++) {
		uintn_t pointer;
		if (!args[5] || args[5] > UINTN_MAX - index * sizeof(pointer) ||
		    dhcp4_read(domain, &pointer,
			       args[5] + index * sizeof(pointer),
			       sizeof(pointer)) != EFI_SUCCESS)
			goto done;
		uint8_t option[257];
		if (dhcp4_read(domain, option, pointer, 1) != EFI_SUCCESS)
			goto done;
		if (!option[0])
			continue;
		if (option[0] == 255 || appended[option[0]] ||
		    pointer == UINTN_MAX ||
		    dhcp4_read(domain, option + 1, pointer + 1, 1) !=
			    EFI_SUCCESS)
			goto done;
		size_t option_length = (size_t)option[1] + 2;
		if (pointer > UINTN_MAX - option_length ||
		    option_length > 4095 - used ||
		    dhcp4_read(domain, option, pointer, option_length) !=
			    EFI_SUCCESS)
			goto done;
		appended[option[0]] = true;
		memcpy(output + used, option, option_length);
		used += option_length;
	}
	bool ended = false;
	for (size_t offset = 240; offset < header.length;) {
		uint8_t code = seed[offset++];
		if (!code)
			continue;
		if (code == 255) {
			ended = true;
			break;
		}
		if (offset >= header.length)
			goto done;
		size_t length = seed[offset++];
		if (length > header.length - offset)
			goto done;
		if (!deleted[code] && !appended[code]) {
			if (length + 2 > 4095 - used)
				goto done;
			output[used++] = code;
			output[used++] = (uint8_t)length;
			memcpy(output + used, seed + offset, length);
			used += length;
		}
		offset += length;
	}
	if (!ended)
		goto done;
	output[used++] = 255;
	uintn_t pool = 0;
	status = efi_domain_allocate_pool(domain, efi_bs_data,
					  sizeof(header) + used, &pool);
	if (status != EFI_SUCCESS)
		goto done;
	header.size = sizeof(header) + used;
	header.length = used;
	status = dhcp4_write(domain, pool, &header, sizeof(header));
	if (status == EFI_SUCCESS)
		status = dhcp4_write(domain, pool + sizeof(header), output,
				     used);
	if (status == EFI_SUCCESS)
		status = dhcp4_write(domain, args[6], &pool, sizeof(pool));
	if (status != EFI_SUCCESS)
		(void)efi_domain_free_pool(domain, pool);
done:
	free(seed);
	free(output);
	return status;
}

static void dhcp4_tx_finish(efi_domain *domain, efi_net_child *child,
			    efi_status status)
{
	uint32_t count = child->dhcp4_tx_reply ? 1 : 0;
	uintn_t reply_pool = child->dhcp4_tx_reply;
	if (dhcp4_write(domain,
			child->dhcp4_tx_token +
				offsetof(efi_dhcp4_transmit_receive_token,
					 response_count),
			&count, sizeof(count)) != EFI_SUCCESS ||
	    dhcp4_write(domain,
			child->dhcp4_tx_token +
				offsetof(efi_dhcp4_transmit_receive_token,
					 response_list),
			&child->dhcp4_tx_reply,
			sizeof(child->dhcp4_tx_reply)) != EFI_SUCCESS)
		status = EFI_INVALID_PARAMETER;
	if (dhcp4_write(domain,
			child->dhcp4_tx_token +
				offsetof(efi_dhcp4_transmit_receive_token,
					 status),
			&status, sizeof(status)) != EFI_SUCCESS)
		status = EFI_INVALID_PARAMETER;
	if (status != EFI_SUCCESS && reply_pool) {
		efi_status free_status = efi_domain_free_pool(domain, reply_pool);
		if (free_status != EFI_SUCCESS)
			log_error("DHCP reply pool release failed: %u",
				(unsigned)free_status);
	}
	child->dhcp4_tx_reply = 0;
	if (child->file)
		file_unref(child->file);
	child->file = NULL;
	child->sock = NULL;
	if (child->dhcp4_tx_event) {
		(void)efi_event_signal_pin(domain, child->dhcp4_tx_event);
		efi_event_release(domain, child->dhcp4_tx_event);
	}
	child->dhcp4_result = status;
	child->dhcp4_tx_event = NULL;
	child->dhcp4_tx_token = 0;
}

static efi_status dhcp4_transmit_receive(efi_domain *domain,
					 efi_net_child *child, uintn_t address)
{
	if (child->dhcp4_event || child->dhcp4_tx_token || child->sock)
		return EFI_ACCESS_DENIED;
	if (!efi_net_capable(child->nic->state, NS_CAP_NET_RAW))
		return EFI_ACCESS_DENIED;
	efi_dhcp4_transmit_receive_token token;
	if (dhcp4_read(domain, &token, address, sizeof(token)) != EFI_SUCCESS)
		return EFI_NOT_FOUND;
	if (!efi_provider_user_range(domain->mm, address, sizeof(token),
				    VM_WRITE))
		return EFI_ACCESS_DENIED;
	if (!token.timeout_value || token.timeout_value > 30)
		return EFI_INVALID_PARAMETER;
	if (token.listen_point_count || token.listen_points ||
	    token.gateway_address.Addr[0] || token.gateway_address.Addr[1] ||
	    token.gateway_address.Addr[2] || token.gateway_address.Addr[3] ||
	    (token.remote_port && token.remote_port != 67) ||
	    memcmp(token.remote_address.Addr,
		   (const uint8_t[]){ 255, 255, 255, 255 }, 4))
		return EFI_UNSUPPORTED;
	efi_dhcp4_packet header;
	uintn_t packet_address = (uintn_t)token.packet;
	if (dhcp4_read(domain, &header, packet_address, sizeof(header)) !=
	    EFI_SUCCESS)
		return EFI_NOT_FOUND;
	if (header.length < 241 || header.length > 1024 ||
	    header.size < sizeof(header) + header.length ||
	    packet_address > UINTN_MAX - sizeof(header))
		return EFI_INVALID_PARAMETER;
	void *(*alloc_hook)(size_t) = NULL;
	void (*free_hook)(void *) = NULL;
#ifdef CONFIG_SELFTEST
	alloc_hook = __atomic_load_n(&dhcp4_packet_alloc_hook,
				     __ATOMIC_ACQUIRE);
	free_hook = __atomic_load_n(&dhcp4_packet_free_hook,
				    __ATOMIC_ACQUIRE);
#endif
	uint8_t *packet = alloc_hook ? alloc_hook(header.length) :
				      malloc(header.length);
	if (!packet)
		return EFI_OUT_OF_RESOURCES;
	efi_status status = EFI_INVALID_PARAMETER;
	if (dhcp4_read(domain, packet, packet_address + sizeof(header),
		       header.length) != EFI_SUCCESS)
		goto out;
	if (packet[0] != 1 || packet[1] != 1 || packet[2] != 6 || packet[3] ||
	    memcmp(packet + 28, child->nic->mac, 6) ||
	    memcmp(packet + 236, (const uint8_t[]){ 99, 130, 83, 99 }, 4))
		goto out;
	bool ended = false;
	for (size_t offset = 240; offset < header.length;) {
		uint8_t code = packet[offset++];
		if (!code)
			continue;
		if (code == 255) {
			ended = true;
			break;
		}
		if (offset >= header.length)
			goto out;
		size_t length = packet[offset++];
		if (length > header.length - offset)
			goto out;
		offset += length;
	}
	if (!ended)
		goto out;
	efi_domain_event *event = NULL;
	if (token.completion_event) {
		status = efi_event_pin(domain, (uintn_t)token.completion_event,
				       &event);
		if (status != EFI_SUCCESS)
			goto out;
	}
	int result = dhcp4_open(child);
	if (result) {
		if (event)
			efi_event_release(domain, event);
		status = efi_net_errno(result);
		goto out;
	}
	uint8_t frame[EFI_NET_FRAME_MAX], zero_ip[4] = { 0 }, broadcast_ip[4];
	uint8_t broadcast_mac[ETH_ALEN];
	size_t frame_length = 0, sent = 0;
	memset(broadcast_ip, 255, sizeof(broadcast_ip));
	memset(broadcast_mac, 255, sizeof(broadcast_mac));
	if (!efi_net_dhcp_frame_build(frame, sizeof(frame), child->nic->mac,
				       broadcast_mac, zero_ip, broadcast_ip,
				       68, 67, packet, header.length, &frame_length)) {
		file_unref(child->file);
		child->file = NULL;
		child->sock = NULL;
		if (event)
			efi_event_release(domain, event);
		status = EFI_DEVICE_ERROR;
		goto out;
	}
	struct sockaddr_ll remote = { .sll_family = AF_PACKET,
					 .sll_protocol = htons(ETH_P_IP),
					 .sll_ifindex = (int)child->nic->ifindex,
					 .sll_halen = ETH_ALEN };
	memcpy(remote.sll_addr, broadcast_mac, ETH_ALEN);
	socket_address destination = { .length = sizeof(remote) };
	memcpy(destination.data, &remote, sizeof(remote));
	socket_iovec iov = { .base = (uintn_t)frame, .length = frame_length };
	socket_message message = { .iov = &iov, .iov_count = 1,
				   .length = frame_length, .name = destination,
				   .has_name = true, .flags = MSG_DONTWAIT | MSG_NOSIGNAL };
	result = socket_sendmsg(child->sock, &message, &sent);
	if (result || sent != frame_length) {
		file_unref(child->file);
		child->file = NULL;
		child->sock = NULL;
		if (event)
			efi_event_release(domain, event);
		status = result ? efi_net_errno(result) : EFI_DEVICE_ERROR;
		goto out;
	}
	child->dhcp4_xid = (uint32_t)packet[4] << 24 |
			   (uint32_t)packet[5] << 16 |
			   (uint32_t)packet[6] << 8 | packet[7];
	token.status = EFI_NOT_READY;
	token.response_count = 0;
	token.response_list = NULL;
	if (dhcp4_write(domain, address, &token, sizeof(token)) !=
	    EFI_SUCCESS) {
		file_unref(child->file);
		child->file = NULL;
		child->sock = NULL;
		if (event)
			efi_event_release(domain, event);
		status = EFI_INVALID_PARAMETER;
		goto out;
	}
	child->dhcp4_tx_event = event;
	child->dhcp4_tx_token = address;
	child->dhcp4_tx_reply = 0;
	child->dhcp4_result = EFI_NOT_READY;
	child->dhcp4_tx_deadline =
		timer_deadline(timer_read_milliseconds(),
			       (uint64_t)token.timeout_value * 1000);
	child->dhcp4_sync = !event;
	if (event) {
		status = dhcp4_async_wake(domain, child);
	} else {
		while (child->dhcp4_tx_token) {
			if (!efi_event_live(domain)) {
				dhcp4_tx_finish(domain, child, EFI_ABORTED);
				break;
			}
			dhcp4_pump_unlocked(child);
			if (child->dhcp4_tx_token)
				dhcp4_sync_wait(child);
		}
		status = child->dhcp4_result;
	}
	child->dhcp4_sync = false;
out:
	if (free_hook)
		free_hook(packet);
	else
		free(packet);
	return status;
}

static void dhcp4_tx_pump(efi_domain *domain, efi_net_child *child)
{
	if (timer_read_milliseconds() >= child->dhcp4_tx_deadline) {
		dhcp4_tx_finish(domain, child,
				child->dhcp4_tx_reply ? EFI_SUCCESS :
							EFI_TIMEOUT);
		return;
	}
	for(unsigned received=0;received<DHCP4_RX_FRAME_BUDGET;received++){
		uint8_t frame[EFI_NET_FRAME_MAX];
		uint8_t control[CMSG_SPACE(sizeof(struct tpacket_auxdata))]={0};
		const uint8_t *packet;
		uint8_t source_mac[ETH_ALEN];
		socket_iovec iov = { .base = (uintn_t)frame,
				     .length = sizeof(frame) };
		socket_message message = { .iov = &iov,
					   .iov_count = 1,
					   .length = sizeof(frame),
					   .control = {.address=(uintn_t)control,
						       .length=sizeof(control)},
					   .flags = MSG_DONTWAIT };
		size_t length = 0;
		int result = socket_recvmsg(child->sock, &message, &length);
		if (result == EAGAIN || result == EINTR)
			return;
		if (result) {
			dhcp4_tx_finish(domain, child, efi_net_errno(result));
			return;
		}
		if (child->dhcp4_tx_reply || (message.result_flags & MSG_TRUNC) ||
		    length > sizeof(frame) ||
		    !efi_net_dhcp_frame_parse(frame, length, child->nic->mac, &packet,
					       &length, source_mac,
					       dhcp4_checksum_validated(&message,control)))
			continue;
		efi_net_dhcp_reply reply;
		if (!efi_net_dhcp_parse(packet, length, child->dhcp4_xid,
					child->nic->mac, &reply))
			continue;
		memcpy(child->dhcp4_server_mac, source_mac, ETH_ALEN);
		child->dhcp4_server_mac_valid = true;
		uintn_t pool = 0;
		efi_status status = efi_domain_allocate_pool(
			domain, efi_bs_data, sizeof(efi_dhcp4_packet) + length, &pool);
		if (status != EFI_SUCCESS) {
			dhcp4_tx_finish(domain, child, status);
			return;
		}
		efi_dhcp4_packet header = { .size = sizeof(header) + length,
					    .length = length };
		if (dhcp4_write(domain, pool, &header, sizeof(header)) != EFI_SUCCESS ||
		    dhcp4_write(domain, pool + sizeof(header), packet, length) !=
			    EFI_SUCCESS) {
			(void)efi_domain_free_pool(domain, pool);
			dhcp4_tx_finish(domain, child, EFI_DEVICE_ERROR);
			return;
		}
		child->dhcp4_tx_reply = pool;
		return;
	}
}

static void dhcp4_pump_unlocked(efi_net_child *child)
{
	efi_domain *domain = child->nic->state->domain;
	if (child->dhcp4_tx_token && child->sock) {
		dhcp4_tx_pump(domain, child);
		return;
	}
	uint64_t now = timer_read_milliseconds();
	if (child->dhcp4_expiry && now >= child->dhcp4_expiry) {
		dhcp4_clear_lease(child);
		dhcp4_complete(domain, child, false);
		return;
	}
	if (child->dhcp4_state == DHCP4_BOUND && child->dhcp4_renew_at &&
	    now >= child->dhcp4_renew_at) {
		if (dhcp4_open(child)) {
			child->dhcp4_renew_at = timer_deadline(now, 1000);
			return;
		}
		child->dhcp4_xid = net_random_u32();
		child->dhcp4_attempts = 0;
		child->dhcp4_retry_at = 0;
		child->dhcp4_state = now >= child->dhcp4_rebind_at ?
					     DHCP4_REBINDING :
					     DHCP4_RENEWING;
	}
	if (child->dhcp4_state == DHCP4_RENEWING && child->dhcp4_rebind_at &&
	    now >= child->dhcp4_rebind_at) {
		child->dhcp4_state = DHCP4_REBINDING;
		child->dhcp4_attempts = 0;
		child->dhcp4_retry_at = 0;
	}
	if (!child->sock)
		return;
	if (now >= child->dhcp4_retry_at) {
		if (child->dhcp4_attempts >= DHCP4_ATTEMPTS) {
			if (child->dhcp4_state == DHCP4_RENEWING ||
			    child->dhcp4_state == DHCP4_REBINDING) {
				child->dhcp4_renew_at =
					timer_deadline(now, dhcp4_retry_delay(
						child->dhcp4_attempts));
			}
			dhcp4_complete(domain, child, false);
			return;
		}
		dhcp4_send(domain, child);
		if (!child->sock)
			return;
	}
	for(unsigned received=0;received<DHCP4_RX_FRAME_BUDGET;received++){
		uint8_t frame[EFI_NET_FRAME_MAX];
		uint8_t control[CMSG_SPACE(sizeof(struct tpacket_auxdata))]={0};
		const uint8_t *packet;
		uint8_t source_mac[ETH_ALEN];
		socket_iovec iov = { .base = (uintn_t)frame,
				     .length = sizeof(frame) };
			socket_message message = { .iov = &iov,
					   .iov_count = 1,
					   .length = sizeof(frame),
						   .control = {.address=(uintn_t)control,
							       .length=sizeof(control)},
					   .flags = MSG_DONTWAIT };
		size_t length = 0;
		int result = socket_recvmsg(child->sock, &message, &length);
		if (result == EAGAIN || result == EINTR)
			return;
		if (result) {
			dhcp4_complete(domain, child, false);
			return;
		}
		if ((message.result_flags & MSG_TRUNC) || length > sizeof(frame) ||
		    !efi_net_dhcp_frame_parse(frame, length, child->nic->mac, &packet,
					       &length, source_mac,
					       dhcp4_checksum_validated(&message,control)))
			continue;
		efi_net_dhcp_reply reply;
		if (!efi_net_dhcp_parse(packet, length, child->dhcp4_xid,
					child->nic->mac, &reply))
			continue;
		memcpy(child->dhcp4_server_mac, source_mac, ETH_ALEN);
		child->dhcp4_server_mac_valid = true;
		if (child->dhcp4_state == DHCP4_SELECTING && reply.type == 2) {
			child->dhcp4_lease = reply;
			child->dhcp4_state = DHCP4_REQUESTING;
			child->dhcp4_attempts = 0;
			child->dhcp4_retry_at = 0;
			return;
		}
		if (child->dhcp4_state != DHCP4_REQUESTING &&
		    child->dhcp4_state != DHCP4_RENEWING &&
		    child->dhcp4_state != DHCP4_REBINDING)
			continue;
		if (child->dhcp4_state != DHCP4_REBINDING &&
		    memcmp(reply.server, child->dhcp4_lease.server, 4))
			continue;
		if (reply.type == 6) {
			dhcp4_clear_lease(child);
			dhcp4_complete(domain, child, false);
			return;
		}
		if (reply.type != 5 ||
		    memcmp(reply.address, child->dhcp4_lease.address, 4))
			continue;
		child->dhcp4_lease = reply;
		uint32_t seconds = reply.lease_seconds ?: 604800U;
		child->dhcp4_expiry = seconds == UINT32_MAX ?
					      0 :
					      timer_deadline(timer_read_milliseconds(),
							     (uint64_t)seconds * 1000);
		if (child->dhcp4_expiry) {
			uint64_t renew, rebind;

			if (!efi_net_dhcp_timers(&reply, &renew, &rebind)) {
				dhcp4_complete(domain, child, false);
				return;
			}
			child->dhcp4_renew_at = timer_deadline(now, renew);
			child->dhcp4_rebind_at = timer_deadline(now, rebind);
		}else{
			child->dhcp4_renew_at=0;
			child->dhcp4_rebind_at=0;
		}
		memcpy(child->dhcp4_reply_packet, packet, length);
		child->dhcp4_reply_length = length;
		dhcp4_complete(domain, child, true);
		return;
	}
}

void efi_net_dhcp4_pump(efi_net_child *child)
{
	if (child->dhcp4_sync)
		return;
	dhcp4_pump_unlocked(child);
}

efi_status efi_net_dhcp4(efi_domain *domain, efi_net_child *child,
			 unsigned method, const uint64_t *args)
{
	if (child->kind != EFI_NET_CHILD_DHCP4 || args[0] != child->backing)
		return EFI_INVALID_PARAMETER;
	switch (method) {
	case EFI_NET_DHCP4_GET_MODE_DATA:
		return dhcp4_mode(domain, child, args[1]);
	case EFI_NET_DHCP4_CONFIGURE:
		return dhcp4_configure(domain, child, args[1]);
	case EFI_NET_DHCP4_START:
		return dhcp4_start(domain, child, args[1]);
	case EFI_NET_DHCP4_RENEW_REBIND:
		if (args[1] > 1)
			return EFI_INVALID_PARAMETER;
		return dhcp4_renew(domain, child, args[1], args[2]);
	case EFI_NET_DHCP4_RELEASE:
		return dhcp4_release(domain, child);
	case EFI_NET_DHCP4_BUILD:
		return dhcp4_build(domain, args);
	case EFI_NET_DHCP4_TRANSMIT_RECEIVE:
		return dhcp4_transmit_receive(domain, child, args[1]);
	case EFI_NET_DHCP4_STOP:
		efi_net_dhcp4_abort(domain, child);
		return EFI_SUCCESS;
	default:
		return EFI_UNSUPPORTED;
	}
}
