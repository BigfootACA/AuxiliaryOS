#include "packet.h"
#include <string.h>

static uint16_t be16(const uint8_t *data)
{
	return (uint16_t)((uint16_t)data[0] << 8 | data[1]);
}

static uint32_t be32(const uint8_t *data)
{
	return (uint32_t)data[0] << 24 | (uint32_t)data[1] << 16 |
	       (uint32_t)data[2] << 8 | data[3];
}

static bool dhcp_unicast(const uint8_t address[4]);

static uint16_t checksum(const uint8_t *data, size_t length, uint32_t sum)
{
	while (length > 1) {
		sum += (uint16_t)((uint16_t)data[0] << 8 | data[1]);
		data += 2;
		length -= 2;
	}
	if (length)
		sum += (uint16_t)data[0] << 8;
	while (sum >> 16)
		sum = (sum & 0xffffU) + (sum >> 16);
	return (uint16_t)~sum;
}

static bool mac_unicast(const uint8_t mac[6])
{
	bool nonzero = false;
	for (size_t index = 0; index < 6; index++)
		nonzero |= mac[index] != 0;
	return nonzero && !(mac[0] & 1);
}

bool efi_net_dhcp_frame_build(uint8_t *frame, size_t capacity,
			      const uint8_t source_mac[6],
			      const uint8_t destination_mac[6],
			      const uint8_t source_ip[4],
			      const uint8_t destination_ip[4], uint16_t source_port,
			      uint16_t destination_port, const uint8_t *payload,
			      size_t payload_length, size_t *length)
{
	size_t total = 14 + 20 + 8 + payload_length;
	uint8_t *ip, *udp;
	if (!frame || !source_mac || !destination_mac || !source_ip ||
	    !destination_ip || (!payload && payload_length) || !length ||
	    !mac_unicast(source_mac) || payload_length > UINT16_MAX - 28 ||
	    capacity < total)
		return false;
	memcpy(frame, destination_mac, 6);
	memcpy(frame + 6, source_mac, 6);
	frame[12] = 8;
	frame[13] = 0;
	ip = frame + 14;
	ip[0] = 0x45;
	ip[2] = (uint8_t)((20 + 8 + payload_length) >> 8);
	ip[3] = (uint8_t)(20 + 8 + payload_length);
	ip[6] = 0x40;
	ip[8] = 64;
	ip[9] = 17;
	memcpy(ip + 12, source_ip, 4);
	memcpy(ip + 16, destination_ip, 4);
	ip[10] = 0;
	ip[11] = 0;
	uint16_t ip_sum = checksum(ip, 20, 0);
	ip[10] = (uint8_t)(ip_sum >> 8);
	ip[11] = (uint8_t)ip_sum;
	udp = ip + 20;
	udp[0] = (uint8_t)(source_port >> 8);
	udp[1] = (uint8_t)source_port;
	udp[2] = (uint8_t)(destination_port >> 8);
	udp[3] = (uint8_t)destination_port;
	udp[4] = (uint8_t)((8 + payload_length) >> 8);
	udp[5] = (uint8_t)(8 + payload_length);
	udp[6] = 0;
	udp[7] = 0;
	memcpy(udp + 8, payload, payload_length);
	uint32_t pseudo = 17 + (uint32_t)(8 + payload_length);
	pseudo += ((uint32_t)source_ip[0] << 8 | source_ip[1]) +
		  ((uint32_t)source_ip[2] << 8 | source_ip[3]) +
		  ((uint32_t)destination_ip[0] << 8 | destination_ip[1]) +
		  ((uint32_t)destination_ip[2] << 8 | destination_ip[3]);
	uint16_t udp_sum = checksum(udp, 8 + payload_length, pseudo);
	udp[6] = (uint8_t)(udp_sum >> 8);
	udp[7] = (uint8_t)udp_sum;
	*length = total;
	return true;
}

bool efi_net_dhcp_frame_parse(const uint8_t *frame, size_t length,
			      const uint8_t local_mac[6], const uint8_t **payload,
			      size_t *payload_length, uint8_t source_mac[6],
			      bool checksum_validated)
{
	const uint8_t *ip, *udp;
	size_t ip_length, udp_length;
	uint16_t total;
	if (!frame || !local_mac || !payload || !payload_length ||
	    !source_mac || length < 42 || (frame[12] != 8 || frame[13]))
		return false;
	bool broadcast = true;
	for (size_t index = 0; index < 6; index++)
		if (frame[index] != 0xff)
			broadcast = false;
	if ((!broadcast && memcmp(frame, local_mac, 6)) ||
	    !mac_unicast(frame + 6))
		return false;
	ip = frame + 14;
	if ((ip[0] >> 4) != 4 || (ip[0] & 15) < 5 ||
	    (size_t)(ip[0] & 15) * 4 > length - 14 ||
	    (be16(ip + 6) & 0x3fffU))
		return false;
	ip_length = (size_t)(ip[0] & 15) * 4;
	total = be16(ip + 2);
	if (total < ip_length + 8 || total != length - 14 ||
	    checksum(ip, ip_length, 0) != 0 || ip[9] != 17 ||
		(!dhcp_unicast(ip + 12) &&
		 (ip[16] != 255 || ip[17] != 255 || ip[18] != 255 || ip[19] != 255)) ||
	    (ip[16] & 0xf0) == 0xe0 ||
	    (!ip[16] && !ip[17] && !ip[18] && !ip[19]))
		return false;
	udp = ip + ip_length;
	udp_length = be16(udp + 4);
	if (be16(udp) != 67 || be16(udp + 2) != 68 || udp_length < 8 ||
	    udp_length != total - ip_length ||
		(udp[6] != 0 && !checksum_validated && checksum(udp, udp_length,
		     ((uint32_t)ip[12] << 8 | ip[13]) +
		     ((uint32_t)ip[14] << 8 | ip[15]) +
			 ((uint32_t)ip[16] << 8 | ip[17]) +
			 ((uint32_t)ip[18] << 8 | ip[19]) + 17 + udp_length) != 0))
		return false;
	memcpy(source_mac, frame + 6, 6);
	*payload = udp + 8;
	*payload_length = udp_length - 8;
	return true;
}

static bool dhcp_unicast(const uint8_t address[4])
{
	return address[0] && address[0] != 127 && address[0] < 224;
}

bool efi_net_dhcp_timers(const efi_net_dhcp_reply *reply, uint64_t *renew_ms,
			 uint64_t *rebind_ms)
{
	if (!reply || !renew_ms || !rebind_ms || reply->lease_seconds == UINT32_MAX)
		return false;
	uint64_t duration = (uint64_t)(reply->lease_seconds ?: 604800U) * 1000;
	uint64_t renew = reply->renew_seconds ?
				 (uint64_t)reply->renew_seconds * 1000 : duration / 2;
	uint64_t rebind = reply->rebind_seconds ?
				  (uint64_t)reply->rebind_seconds * 1000 : duration * 7 / 8;
	if (!renew || renew >= rebind || rebind >= duration)
		return false;
	*renew_ms = renew;
	*rebind_ms = rebind;
	return true;
}

bool efi_net_dhcp_build(uint8_t *packet, size_t capacity, uint32_t xid,
			const uint8_t mac[6], uint8_t type,
			const uint8_t address[4], const uint8_t server[4],
			size_t *length)
{
	if (!packet || !mac || !length || (type != 1 && type != 3) ||
	    (type == 3 && (!address || !server)))
		return false;
	size_t required = type == 3 ? 262 : 250;
	if (capacity < required)
		return false;
	for (size_t index = 0; index < required; index++)
		packet[index] = 0;
	packet[0] = 1;
	packet[1] = 1;
	packet[2] = 6;
	packet[4] = (uint8_t)(xid >> 24);
	packet[5] = (uint8_t)(xid >> 16);
	packet[6] = (uint8_t)(xid >> 8);
	packet[7] = (uint8_t)xid;
	packet[10] = 0x80;
	for (size_t index = 0; index < 6; index++)
		packet[28 + index] = mac[index];
	packet[236] = 99;
	packet[237] = 130;
	packet[238] = 83;
	packet[239] = 99;
	size_t offset = 240;
	packet[offset++] = 53;
	packet[offset++] = 1;
	packet[offset++] = type;
	if (type == 3) {
		packet[offset++] = 50;
		packet[offset++] = 4;
		for (size_t index = 0; index < 4; index++)
			packet[offset++] = address[index];
		packet[offset++] = 54;
		packet[offset++] = 4;
		for (size_t index = 0; index < 4; index++)
			packet[offset++] = server[index];
	}
	packet[offset++] = 55;
	packet[offset++] = 4;
	packet[offset++] = 1;
	packet[offset++] = 3;
	packet[offset++] = 6;
	packet[offset++] = 51;
	packet[offset++] = 255;
	*length = offset;
	return true;
}

bool efi_net_dhcp_build_lease(uint8_t *packet, size_t capacity, uint32_t xid,
			      const uint8_t mac[6], uint8_t type,
			      const uint8_t address[4], const uint8_t server[4],
			      bool broadcast, size_t *length)
{
	if (!packet || !mac || !address || !server || !length ||
	    (type != 3 && type != 7) || capacity < 250)
		return false;
	for (size_t index = 0; index < 250; index++)
		packet[index] = 0;
	packet[0] = 1;
	packet[1] = 1;
	packet[2] = 6;
	packet[4] = (uint8_t)(xid >> 24);
	packet[5] = (uint8_t)(xid >> 16);
	packet[6] = (uint8_t)(xid >> 8);
	packet[7] = (uint8_t)xid;
	if (broadcast)
		packet[10] = 0x80;
	for (size_t index = 0; index < 4; index++)
		packet[12 + index] = address[index];
	for (size_t index = 0; index < 6; index++)
		packet[28 + index] = mac[index];
	packet[236] = 99;
	packet[237] = 130;
	packet[238] = 83;
	packet[239] = 99;
	packet[240] = 53;
	packet[241] = 1;
	packet[242] = type;
	size_t offset = 243;
	if (type == 7) {
		packet[offset++] = 54;
		packet[offset++] = 4;
		for (size_t index = 0; index < 4; index++)
			packet[offset++] = server[index];
	}
	packet[offset++] = 255;
	*length = offset;
	return true;
}

bool efi_net_dns_build(uint8_t *packet, size_t capacity, uint16_t xid,
		       const char *question, size_t *length)
{
	if (!packet || !question || !length)
		return false;
	size_t input = 0, label = 0;
	while (input <= 253 && question[input]) {
		uint8_t value = (uint8_t)question[input];
		if (value == '.') {
			if (!label)
				return false;
			label = 0;
		} else {
			if (value < 33 || value > 126 || ++label > 63)
				return false;
		}
		input++;
	}
	if (!input || input > 253 || !label || capacity < input + 18)
		return false;
	for (size_t index = 0; index < input + 18; index++)
		packet[index] = 0;
	packet[0] = (uint8_t)(xid >> 8);
	packet[1] = (uint8_t)xid;
	packet[2] = 1;
	packet[5] = 1;
	size_t offset = 12, start = offset++;
	for (size_t index = 0; index < input; index++) {
		if (question[index] == '.') {
			packet[start] = (uint8_t)(offset - start - 1);
			start = offset++;
		} else
			packet[offset++] = (uint8_t)question[index];
	}
	packet[start] = (uint8_t)(offset - start - 1);
	packet[offset++] = 0;
	packet[offset++] = 0;
	packet[offset++] = 1;
	packet[offset++] = 0;
	packet[offset++] = 1;
	*length = offset;
	return true;
}

bool efi_net_dhcp_parse(const uint8_t *packet, size_t length, uint32_t xid,
			const uint8_t mac[6], efi_net_dhcp_reply *reply)
{
	if (!packet || !mac || !reply || length < 240 ||
	    length > EFI_NET_DHCP_PACKET_MAX || packet[0] != 2 ||
	    packet[1] != 1 || packet[2] != 6 || be32(packet + 4) != xid ||
	    (be16(packet + 10) & 0x7fffU) || be32(packet + 236) != 0x63825363U)
		return false;
	for (size_t index = 0; index < 6; index++)
		if (packet[28 + index] != mac[index])
			return false;
	efi_net_dhcp_reply parsed = { 0 };
	for (size_t index = 0; index < 4; index++)
		parsed.address[index] = packet[16 + index];
	bool type = false, server = false, lease = false, mask = false,
	     router = false, dns = false, end = false;
	bool renew = false, rebind = false;
	size_t offset = 240;
	while (offset < length) {
		uint8_t code = packet[offset++];
		if (!code)
			continue;
		if (code == 255) {
			end = true;
			break;
		}
		if (offset >= length)
			return false;
		size_t count = packet[offset++];
		if (count > length - offset)
			return false;
		const uint8_t *value = packet + offset;
		switch (code) {
		case 1: {
			if (mask || count != 4)
				return false;
			uint32_t value_mask = be32(value);
			uint32_t inverse = ~value_mask;
			if (!value_mask || (inverse & (inverse + 1)))
				return false;
			mask = true;
			for (size_t index = 0; index < 4; index++)
				parsed.mask[index] = value[index];
			break;
		}
		case 3:
		case 6: {
			if (!count || count % 4)
				return false;
			bool *seen = code == 3 ? &router : &dns;
			uint8_t *output = code == 3 ? parsed.router :
						      parsed.dns;
			if (*seen)
				return false;
			for (size_t index = 0; index < count; index += 4)
				if (!dhcp_unicast(value + index))
					return false;
			*seen = true;
			for (size_t index = 0; index < 4; index++)
				output[index] = value[index];
			break;
		}
		case 51:
			if (lease || count != 4)
				return false;
			lease = true;
			parsed.lease_seconds = be32(value);
			break;
		case 52:
			return false;
		case 53:
			if (type || count != 1)
				return false;
			type = true;
			parsed.type = value[0];
			break;
		case 54:
			if (server || count != 4)
				return false;
			server = true;
			for (size_t index = 0; index < 4; index++)
				parsed.server[index] = value[index];
			break;
		case 58:
		case 59: {
			bool *seen = code == 58 ? &renew : &rebind;
			uint32_t *seconds = code == 58 ? &parsed.renew_seconds :
							 &parsed.rebind_seconds;
			if (*seen || count != 4)
				return false;
			*seen = true;
			*seconds = be32(value);
			if (!*seconds)
				return false;
			break;
		}
		}
		offset += count;
	}
	if (parsed.type == 5 && !be32(parsed.address))
		for (size_t index = 0; index < 4; index++)
			parsed.address[index] = packet[12 + index];
	if (!end || !type || !server ||
	    (parsed.type != 2 && parsed.type != 5 && parsed.type != 6) ||
	    !dhcp_unicast(parsed.server) ||
	    (parsed.type != 6 && (!mask || !dhcp_unicast(parsed.address))) ||
	    (lease && !parsed.lease_seconds))
		return false;
	if ((renew || rebind) &&
	    (!lease || parsed.lease_seconds == UINT32_MAX ||
	     (renew && parsed.renew_seconds >= parsed.lease_seconds) ||
	     (rebind && parsed.rebind_seconds >= parsed.lease_seconds) ||
	     (renew && rebind && parsed.renew_seconds >= parsed.rebind_seconds)))
		return false;
	if (parsed.lease_seconds != UINT32_MAX) {
		uint64_t renew_ms, rebind_ms;

		if (!efi_net_dhcp_timers(&parsed, &renew_ms, &rebind_ms))
			return false;
	}
	if (parsed.type != 6) {
		uint32_t host = be32(parsed.address) & ~be32(parsed.mask);
		uint32_t host_mask = ~be32(parsed.mask);
		if (host_mask > 1 && (!host || host == host_mask))
			return false;
	}
	*reply = parsed;
	return true;
}

static uint8_t lowercase(uint8_t value)
{
	return value >= 'A' && value <= 'Z' ? (uint8_t)(value + 'a' - 'A') :
					      value;
}

static bool dns_name(const uint8_t *packet, size_t length, size_t *offset,
		     char name[254])
{
	size_t cursor = *offset, used = 0, next = 0, depth = 0;
	bool jumped = false;
	while (cursor < length) {
		uint8_t label = packet[cursor++];
		if ((label & 0xc0U) == 0xc0U) {
			if (cursor >= length || ++depth > 32)
				return false;
			size_t target = ((size_t)(label & 0x3fU) << 8) |
					packet[cursor++];
			if (target >= cursor - 2)
				return false;
			if (!jumped) {
				next = cursor;
				jumped = true;
			}
			cursor = target;
			continue;
		}
		if (label & 0xc0U)
			return false;
		if (!label) {
			name[used] = 0;
			*offset = jumped ? next : cursor;
			return true;
		}
		if (label > 63 || label > length - cursor ||
		    used + label + (used ? 1 : 0) > 253)
			return false;
		if (used)
			name[used++] = '.';
		for (size_t index = 0; index < label; index++) {
			uint8_t value = packet[cursor++];
			if (!value || value == '.')
				return false;
			name[used++] = (char)lowercase(value);
		}
	}
	return false;
}

static bool dns_equal(const char *left, const char *right)
{
	if (!left || !right)
		return false;
	while (*left && *right) {
		if (lowercase((uint8_t)*left++) != lowercase((uint8_t)*right++))
			return false;
	}
	return !*left && !*right;
}

int efi_net_dns_parse(const uint8_t *packet, size_t length, uint16_t xid,
		      const char *question, uint8_t address[4])
{
	if (!packet || !question || !address || length < 12 ||
	    be16(packet) != xid || (be16(packet + 2) & 0xfbe0U) != 0x8180U ||
	    be16(packet + 4) != 1)
		return false;
	uint16_t rcode = be16(packet + 2) & 15U;
	if (rcode != 0 && rcode != 3)
		return false;
	size_t offset = 12;
	char name[254];
	if (!dns_name(packet, length, &offset, name) ||
	    !dns_equal(name, question) || length - offset < 4 ||
	    be16(packet + offset) != 1 || be16(packet + offset + 2) != 1)
		return false;
	offset += 4;
	uint32_t answers = be16(packet + 6),
		 records = answers + be16(packet + 8) + be16(packet + 10);
	size_t records_offset = offset;
	char wanted[254];
	for (size_t index = 0; index < sizeof(wanted); index++) {
		wanted[index] = name[index];
		if (!name[index])
			break;
	}
	for (size_t depth = 0; depth < 16; depth++) {
		bool found = false, chained = false;
		uint8_t result[4] = { 0 };
		char next[254] = { 0 };
		offset = records_offset;
		for (uint32_t index = 0; index < records; index++) {
			if (!dns_name(packet, length, &offset, name) ||
			    length - offset < 10)
				return false;
			uint16_t type = be16(packet + offset),
				 class = be16(packet + offset + 2);
			size_t data_length = be16(packet + offset + 8);
			offset += 10;
			if (data_length > length - offset)
				return false;
			if (class == 1 &&
			    (type == 2 || type == 5 || type == 12)) {
				size_t name_offset = offset;
				char target[254];
				if (!dns_name(packet, length, &name_offset,
					      target) ||
				    name_offset != offset + data_length)
					return false;
				if (index < answers && type == 5 &&
				    dns_equal(name, wanted)) {
					if (chained ||
					    dns_equal(target, wanted))
						return false;
					for (size_t byte = 0;
					     byte < sizeof(next); byte++) {
						next[byte] = target[byte];
						if (!target[byte])
							break;
					}
					chained = true;
				}
			}
			if (index < answers && type == 1 && class == 1) {
				if (data_length != 4)
					return false;
				if (!dhcp_unicast(packet + offset))
					return false;
				if (!found && dns_equal(name, wanted)) {
					for (size_t byte = 0; byte < 4; byte++)
						result[byte] =
							packet[offset + byte];
					found = true;
				}
			}
			offset += data_length;
		}
		if (offset != length || (found && chained))
			return false;
		if (rcode == 3)
			return EFI_NET_DNS_NOT_FOUND;
		if (found) {
			for (size_t index = 0; index < 4; index++)
				address[index] = result[index];
			return true;
		}
		if (!chained)
			return false;
		for (size_t index = 0; index < sizeof(wanted); index++) {
			wanted[index] = next[index];
			if (!next[index])
				break;
		}
	}
	return false;
}
