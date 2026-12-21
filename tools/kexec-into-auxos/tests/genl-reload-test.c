// SPDX-License-Identifier: GPL-2.0
/*
 * Host check for the generic-netlink client: opening the family again must
 * resolve it again, so a module reload cannot leave a stale family id.
 */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#include <linux/genetlink.h>
#include <linux/netlink.h>

static int fake_sock = -1;
static int next_fd = 40;
static int queries;
static int closed;
static bool pending_family;
static bool fail_query;
static uint16_t reply_family;
static uint16_t last_type;
static uint32_t last_seq;

static int fake_socket(int domain, int type, int protocol)
{
	(void)domain;
	(void)type;
	(void)protocol;
	fake_sock = ++next_fd;
	return fake_sock;
}

static int fake_bind(int fd, const struct sockaddr *addr, socklen_t len)
{
	(void)fd;
	(void)addr;
	(void)len;
	return 0;
}

static ssize_t fake_send(int fd, const void *buf, size_t len, int flags)
{
	const struct nlmsghdr *nh = buf;
	const struct genlmsghdr *gh;

	(void)fd;
	(void)flags;
	if (len < NLMSG_LENGTH(GENL_HDRLEN))
		return -1;
	gh = (const void *)((const char *)buf + NLMSG_HDRLEN);
	last_seq = nh->nlmsg_seq;
	if (nh->nlmsg_type == GENL_ID_CTRL && gh->cmd == CTRL_CMD_GETFAMILY) {
		queries++;
		if (fail_query) {
			errno = ENOENT;
			return -1;
		}
		pending_family = true;
	} else {
		pending_family = false;
		last_type = nh->nlmsg_type;
	}
	return (ssize_t)len;
}

static void fill_addr(struct sockaddr *addr, socklen_t *addrlen)
{
	struct sockaddr_nl *nl;

	if (!addr || !addrlen || *addrlen < sizeof(*nl))
		return;
	memset(addr, 0, sizeof(*nl));
	nl = (struct sockaddr_nl *)addr;
	nl->nl_family = AF_NETLINK;
	*addrlen = sizeof(*nl);
}

static ssize_t fake_recvfrom(int fd, void *buf, size_t len, int flags,
			     struct sockaddr *addr, socklen_t *addrlen)
{
	struct nlmsghdr *nh = buf;
	size_t total;

	(void)fd;
	(void)flags;
	fill_addr(addr, addrlen);
	if (pending_family) {
		struct genlmsghdr *gh;
		struct nlattr *na;
		struct nlmsghdr *ack;
		struct nlmsgerr *err;
		uint16_t id = reply_family;
		size_t fam_len, ack_len;

		pending_family = false;
		memset(buf, 0, len);
		nh->nlmsg_len = NLMSG_LENGTH(GENL_HDRLEN);
		nh->nlmsg_type = GENL_ID_CTRL;
		nh->nlmsg_seq = last_seq;
		gh = NLMSG_DATA(nh);
		gh->cmd = CTRL_CMD_NEWFAMILY;
		gh->version = 1;
		na = (void *)((char *)nh + NLMSG_ALIGN(nh->nlmsg_len));
		na->nla_type = CTRL_ATTR_FAMILY_ID;
		na->nla_len = NLA_HDRLEN + sizeof(id);
		memcpy((char *)na + NLA_HDRLEN, &id, sizeof(id));
		nh->nlmsg_len = NLMSG_ALIGN(nh->nlmsg_len) + NLA_ALIGN(na->nla_len);
		fam_len = NLMSG_ALIGN(nh->nlmsg_len);
		ack = (void *)((char *)buf + fam_len);
		ack_len = NLMSG_LENGTH(sizeof(*err));
		ack->nlmsg_len = (uint32_t)ack_len;
		ack->nlmsg_type = NLMSG_ERROR;
		ack->nlmsg_seq = last_seq;
		err = NLMSG_DATA(ack);
		err->error = 0;
		total = fam_len + NLMSG_ALIGN(ack_len);
		return (ssize_t)(total > len ? len : total);
	}
	memset(buf, 0, len);
	nh->nlmsg_len = NLMSG_LENGTH(sizeof(struct nlmsgerr));
	nh->nlmsg_type = NLMSG_ERROR;
	nh->nlmsg_seq = last_seq;
	total = NLMSG_ALIGN(nh->nlmsg_len);
	return (ssize_t)(total > len ? len : total);
}

static int fake_close(int fd)
{
	(void)fd;
	closed++;
	fake_sock = -1;
	return 0;
}

#define socket fake_socket
#define bind fake_bind
#define send fake_send
#define recvfrom fake_recvfrom
#define close fake_close
#include "../kexec-into-auxos-genl.c"
#undef socket
#undef bind
#undef send
#undef recvfrom
#undef close

static int pass, fail;

static void check(bool ok, const char *name)
{
	printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
	if (ok)
		pass++;
	else
		fail++;
}

int main(void)
{
	uint32_t state;

	reply_family = 100;
	if (kia_open() < 0) {
		perror("kia_open first");
		return 2;
	}
	(void)kia_state(&state);
	check(last_type == 100, "the first open resolves the first family id");

	reply_family = 200;
	if (kia_open() < 0) {
		perror("kia_open second");
		return 2;
	}
	(void)kia_state(&state);
	check(queries == 2 && last_type == 200,
	      "opening again re-resolves the family after a module reload");

	kia_close();
	reply_family = 300;
	if (kia_open() < 0) {
		perror("kia_open after close");
		return 2;
	}
	(void)kia_state(&state);
	check(closed > 0 && last_type == 300,
	      "closing the client drops the cached family and socket");
	kia_close();
	return fail != 0;
}
