#include "network-private.h"
#include <linux/if_packet.h>
#include <netinet/in.h>

static efi_status mnp_read(efi_domain *domain, void *data, uintn_t address,
			   size_t size)
{
	if (!address ||
	    !efi_provider_user_range(domain->mm, address, size, VM_READ) ||
	    mm_copy_from_user(domain->mm, data, address, size))
		return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status mnp_write(efi_domain *domain, uintn_t address,
			    const void *data, size_t size)
{
	if (!address ||
	    !efi_provider_user_range(domain->mm, address, size, VM_WRITE) ||
	    mm_copy_to_user(domain->mm, address, data, size))
		return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static void mnp_reset(efi_domain *domain, efi_net_child *child)
{
	efi_net_request_abort_all(domain, &child->rx_queue, EFI_ABORTED);
	efi_net_request_abort_all(domain, &child->tx_queue, EFI_ABORTED);
	if (child->file)
		file_unref(child->file);
	child->file = NULL;
	child->sock = NULL;
	child->configured = false;
	memzero(&child->mnp_config, sizeof(child->mnp_config));
}

static efi_status mnp_configure(efi_domain *domain, efi_net_child *child,
				uintn_t address)
{
	if (!address) {
		mnp_reset(domain, child);
		return EFI_SUCCESS;
	}
	if (!efi_net_capable(child->nic->state, NS_CAP_NET_RAW))
		return EFI_ACCESS_DENIED;
	efi_managed_network_config_data config;
	if (mnp_read(domain, &config, address, sizeof(config)) != EFI_SUCCESS)
		return EFI_INVALID_PARAMETER;
	if (config.enable_unicast_receive > 1 ||
	    config.enable_multicast_receive > 1 ||
	    config.enable_broadcast_receive > 1 ||
	    config.flush_queues_on_reset > 1 ||
	    config.disable_background_polling > 1)
		return EFI_INVALID_PARAMETER;
	if (config.enable_promiscuous_receive ||
	    config.enable_receive_timestamps ||
	    config.received_queue_timeout_value ||
	    config.transmit_queue_timeout_value)
		return EFI_UNSUPPORTED;
	if (child->configured) {
		child->mnp_config = config;
		return EFI_SUCCESS;
	}
	int result = socket_create_file(AF_PACKET, SOCK_RAW | SOCK_NONBLOCK,
					htons(ETH_P_ALL), &child->file);
	if (result)
		return efi_net_errno(result);
	child->sock = socket_from_file(child->file);
	int ignore_outgoing = 1;
	socket_buffer option = { .address = (uintn_t)&ignore_outgoing,
				 .length = sizeof(ignore_outgoing) };
	result = socket_setsockopt(child->sock, SOL_PACKET,
				   PACKET_IGNORE_OUTGOING, &option);
	if (result) {
		mnp_reset(domain, child);
		return efi_net_errno(result);
	}
	struct sockaddr_ll local = { .sll_family = AF_PACKET,
				     .sll_protocol = htons(ETH_P_ALL),
				     .sll_ifindex = (int)child->nic->ifindex };
	socket_address bind_address = { .length = sizeof(local) };
	memcpy(bind_address.data, &local, sizeof(local));
	result = socket_bind(child->sock, &bind_address);
	if (result) {
		mnp_reset(domain, child);
		return efi_net_errno(result);
	}
	child->mnp_config = config;
	child->configured = true;
	return EFI_SUCCESS;
}

static efi_status mnp_transmit(efi_domain *domain, efi_net_child *child,
			       uintn_t token_address)
{
	if (!child->configured)
		return EFI_NOT_STARTED;
	efi_managed_network_completion_token token;
	efi_managed_network_transmit_data tx;
	if (mnp_read(domain, &token, token_address, sizeof(token)) !=
		    EFI_SUCCESS ||
	    !token.event ||
	    mnp_read(domain, &tx, (uintn_t)token.packet.tx_data, sizeof(tx)) !=
		    EFI_SUCCESS ||
	    !tx.fragment_count || tx.fragment_count > EFI_NET_FRAGMENT_MAX ||
	    tx.data_length >
		    child->nic->mode.max_packet_size - EFI_NET_ETH_HEADER ||
	    (tx.destination_address && tx.header_length) ||
	    tx.header_length > EFI_NET_ETH_HEADER)
		return EFI_INVALID_PARAMETER;
	size_t length = tx.data_length + EFI_NET_ETH_HEADER;
	if (length > EFI_NET_FRAME_MAX)
		return EFI_BAD_BUFFER_SIZE;
	uint8_t *frame = malloc(length);
	if (!frame)
		return EFI_OUT_OF_RESOURCES;
	size_t offset = 0;
	efi_status status = EFI_INVALID_PARAMETER;
	memset(frame, 255, ETH_ALEN);
	memcpy(frame + ETH_ALEN, child->nic->mac, ETH_ALEN);
	frame[12] = (uint8_t)(tx.protocol_type >> 8);
	frame[13] = (uint8_t)tx.protocol_type;
	if (tx.destination_address) {
		if (mnp_read(domain, frame, (uintn_t)tx.destination_address,
			     ETH_ALEN) != EFI_SUCCESS)
			goto out;
		if (tx.source_address) {
			if (mnp_read(domain, frame + ETH_ALEN,
				     (uintn_t)tx.source_address,
				     ETH_ALEN) != EFI_SUCCESS)
				goto out;
		}
	}
	uintn_t table =
		(uintn_t)token.packet.tx_data +
		offsetof(efi_managed_network_transmit_data, fragment_table);
	if (table < (uintn_t)token.packet.tx_data)
		goto out;
	for (size_t index = 0; index < tx.fragment_count; index++) {
		efi_managed_network_fragment_data fragment;
		if (table > UINTN_MAX - index * sizeof(fragment) ||
		    mnp_read(domain, &fragment,
			     table + index * sizeof(fragment),
			     sizeof(fragment)) != EFI_SUCCESS ||
		    !fragment.fragment_length ||
		    (index == 0 &&
		     fragment.fragment_length < tx.header_length) ||
		    fragment.fragment_length >
			    tx.data_length + tx.header_length - offset)
			goto out;
		size_t header_bytes = index == 0 ? tx.header_length : 0;
		if (header_bytes &&
		    mnp_read(domain, frame, (uintn_t)fragment.fragment_buffer,
			     header_bytes) != EFI_SUCCESS)
			goto out;
		size_t payload_bytes = fragment.fragment_length - header_bytes;
		if (payload_bytes &&
		    ((uintn_t)fragment.fragment_buffer >
			     UINTN_MAX - header_bytes ||
		     mnp_read(domain,
			      frame + EFI_NET_ETH_HEADER + offset +
				      header_bytes - tx.header_length,
			      (uintn_t)fragment.fragment_buffer + header_bytes,
			      payload_bytes) != EFI_SUCCESS))
			goto out;
		offset += fragment.fragment_length;
	}
	if (offset != tx.data_length + tx.header_length)
		goto out;
	efi_net_request *request = NULL;
	status = efi_net_request_begin(domain, &child->tx_queue,
				       EFI_NET_REQUEST_TRANSMIT, token_address,
				       0, 0, 0, &request);
	if (status != EFI_SUCCESS)
		goto out;
	efi_net_request_publish(request);
	int result = netdev_xmit(child->nic->dev, frame, length);
	efi_net_request_complete(domain, request,
				 result ? efi_net_errno(result) : EFI_SUCCESS);
	status = EFI_SUCCESS;
out:
	free(frame);
	return status;
}

static bool mnp_accept(efi_net_child *child, const uint8_t *frame)
{
	uint16_t protocol = (uint16_t)((uint16_t)frame[12] << 8 | frame[13]);
	if (child->mnp_config.protocol_type_filter &&
	    child->mnp_config.protocol_type_filter != protocol)
		return false;
	bool broadcast = true;
	for (size_t index = 0; index < ETH_ALEN; index++)
		if (frame[index] != 0xff)
			broadcast = false;
	if (broadcast)
		return child->mnp_config.enable_broadcast_receive;
	if (frame[0] & 1)
		return child->mnp_config.enable_multicast_receive;
	return child->mnp_config.enable_unicast_receive &&
	       !memcmp(frame, child->nic->mac, ETH_ALEN);
}

static void mnp_receive_try(efi_domain *domain, efi_net_child *child)
{
	efi_net_request *request = efi_net_request_head(&child->rx_queue);
	if (!request || !child->sock)
		return;
	uint8_t *frame = request->scratch;
	for(unsigned received=0;received<32U;received++){
		socket_iovec iov = { .base = (uintn_t)frame,
				     .length = EFI_NET_FRAME_MAX };
		socket_message message = { .iov = &iov,
					   .iov_count = 1,
					   .length = EFI_NET_FRAME_MAX,
					   .flags = MSG_DONTWAIT };
		size_t length = 0;
		int result = socket_recvmsg(child->sock, &message, &length);
		if (result == EAGAIN || result == EINTR) {
			request->retry = true;
			return;
		}
		if (result) {
			efi_net_request_complete(domain, request,
						 efi_net_errno(result));
			return;
		}
		if ((message.result_flags & MSG_TRUNC) || length < EFI_NET_ETH_HEADER ||
		    length > EFI_NET_FRAME_MAX || !mnp_accept(child, frame))
			continue;
		efi_net_rx_recycle(domain, child);
		size_t total = sizeof(efi_managed_network_receive_data) + length;
		uintn_t pool = 0, signal = 0;
		efi_status status =
			efi_net_mnp_deliver(domain, child, total, &pool, &signal);
		if (status != EFI_SUCCESS) {
			efi_net_request_complete(domain, request, status);
			return;
		}
		uintn_t payload = pool + sizeof(efi_managed_network_receive_data);
		efi_managed_network_receive_data rx = {
			.recycle_event = (void *)signal,
			.packet_length = (uint32_t)length,
			.header_length = EFI_NET_ETH_HEADER,
			.address_length = ETH_ALEN,
			.data_length = (uint32_t)(length - EFI_NET_ETH_HEADER),
			.multicast_flag = !!(frame[0] & 1),
			.protocol_type =
				(uint16_t)((uint16_t)frame[12] << 8 | frame[13]),
			.destination_address = (void *)payload,
			.source_address = (void *)(payload + ETH_ALEN),
			.media_header = (void *)payload,
			.packet_data = (void *)(payload + EFI_NET_ETH_HEADER),
		};
		rx.broadcast_flag = 1;
		for (size_t index = 0; index < ETH_ALEN; index++)
			if (frame[index] != 0xff)
				rx.broadcast_flag = 0;
		if (rx.broadcast_flag)
			rx.multicast_flag = 0;
		if (mnp_write(domain, pool, &rx, sizeof(rx)) != EFI_SUCCESS ||
		    mnp_write(domain, payload, frame, length) != EFI_SUCCESS ||
		    mnp_write(domain,
			      request->token +
				      offsetof(efi_managed_network_completion_token,
					       packet),
			      &pool, sizeof(pool)) != EFI_SUCCESS) {
			efi_net_rx_discard(domain, child, pool);
			status = EFI_INVALID_PARAMETER;
		}
		efi_net_request_complete(domain, request, status);
		return;
	}
	request->retry = true;
}

static efi_status mnp_receive(efi_domain *domain, efi_net_child *child,
			      uintn_t address)
{
	if (!child->configured)
		return EFI_NOT_STARTED;
	efi_net_rx_recycle(domain, child);
	efi_managed_network_completion_token token;
	if (mnp_read(domain, &token, address, sizeof(token)) != EFI_SUCCESS ||
	    !token.event ||
	    !efi_provider_user_range(domain->mm, address, sizeof(token),
				     VM_WRITE))
		return EFI_INVALID_PARAMETER;
	size_t pending = 0;
	list *entry;

	for (entry = list_first(child->rx_queue.pending); entry;
	     entry = list_next(entry)) {
		container_val(request, entry, efi_net_request, node);
		if (request->token == address ||
		    request->event_handle == (uintn_t)token.event)
			return EFI_ACCESS_DENIED;
		pending++;
	}
	if (pending >= EFI_NET_RX_SLOTS)
		return EFI_NOT_READY;
	uint8_t *frame = malloc(EFI_NET_FRAME_MAX);
	if (!frame)
		return EFI_OUT_OF_RESOURCES;
	efi_net_request *request = NULL;
	efi_status status = efi_net_request_begin(domain, &child->rx_queue,
						  EFI_NET_REQUEST_RECEIVE,
						  address, 0, 0, 0, &request);
	if (status != EFI_SUCCESS) {
		free(frame);
		return status;
	}
	request->scratch = frame;
	request->retry = true;
	efi_net_request_publish(request);
	mnp_receive_try(domain, child);
	return EFI_SUCCESS;
}

efi_status efi_net_mnp(efi_domain *domain, efi_net_child *child,
		       unsigned method, const uint64_t *args)
{
	if (child->kind != EFI_NET_CHILD_MNP || args[0] != child->backing)
		return EFI_INVALID_PARAMETER;
	switch (method) {
	case EFI_NET_MNP_GET_MODE_DATA:
		if (args[1] &&
		    mnp_write(domain, args[1], &child->mnp_config,
			      sizeof(child->mnp_config)) != EFI_SUCCESS)
			return EFI_INVALID_PARAMETER;
		if (args[2] &&
		    mnp_write(domain, args[2], &child->nic->mode,
			      sizeof(child->nic->mode)) != EFI_SUCCESS)
			return EFI_INVALID_PARAMETER;
		return child->configured ? EFI_SUCCESS : EFI_NOT_STARTED;
	case EFI_NET_MNP_CONFIGURE:
		return mnp_configure(domain, child, args[1]);
	case EFI_NET_MNP_TRANSMIT:
		return mnp_transmit(domain, child, args[1]);
	case EFI_NET_MNP_RECEIVE:
		return mnp_receive(domain, child, args[1]);
	case EFI_NET_MNP_POLL:
		if (!child->configured)
			return EFI_NOT_STARTED;
		mnp_receive_try(domain, child);
		return EFI_SUCCESS;
	case EFI_NET_MNP_CANCEL: {
		list *entry;

		if (!child->configured)
			return EFI_NOT_STARTED;
		if (!args[1]) {
			efi_net_request_abort_all(domain, &child->rx_queue,
						  EFI_ABORTED);
			efi_net_request_abort_all(domain, &child->tx_queue,
						  EFI_ABORTED);
			return EFI_SUCCESS;
		}
		for (entry = list_first(child->rx_queue.pending); entry;
		     entry = list_next(entry)) {
			container_val(request, entry, efi_net_request, node);
			if (request->token == args[1]) {
				efi_net_request_complete(domain, request,
							 EFI_ABORTED);
				return EFI_SUCCESS;
			}
		}
		return EFI_NOT_FOUND;
	}
	default:
		return EFI_UNSUPPORTED;
	}
}

void efi_net_mnp_pump(efi_net_child *child)
{
	mnp_receive_try(child->nic->state->domain, child);
}
