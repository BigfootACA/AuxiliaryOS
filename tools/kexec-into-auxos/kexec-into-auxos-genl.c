// SPDX-License-Identifier: GPL-2.0
/*
 * A minimal generic netlink client for the kexec-auxos family, so the
 * static loader needs no libnl: one request at a time, each acknowledged.
 * Segment bytes go through a memfd the module reads.
 */
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <linux/genetlink.h>
#include <linux/memfd.h>
#include <linux/netlink.h>
#include "kexec-into-auxos-genl.h"

struct request {
	struct nlmsghdr nh;
	struct genlmsghdr gh;
	char attrs[8192];
	bool overflow;
};

static int sock = -1;
static uint16_t family;
static uint32_t seq;

static void *tail(struct request *m)
{
	return (char *)m + NLMSG_ALIGN(m->nh.nlmsg_len);
}

static void start(struct request *m, uint16_t type, uint8_t cmd, uint8_t version)
{
	memset(m, 0, sizeof(*m));
	m->nh.nlmsg_len = NLMSG_LENGTH(GENL_HDRLEN);
	m->nh.nlmsg_type = type;
	m->nh.nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK;
	m->gh.cmd = cmd;
	m->gh.version = version;
}

static struct nlattr *put(struct request *m, uint16_t type, const void *data, size_t len)
{
	struct nlattr *a = tail(m);
	size_t end = NLMSG_ALIGN(m->nh.nlmsg_len) + NLA_ALIGN(NLA_HDRLEN + len);

	if (end > offsetof(struct request, overflow)) {
		m->overflow = true;
		return NULL;
	}
	a->nla_type = type;
	a->nla_len = NLA_HDRLEN + len;
	if (len)
		memcpy((char *)a + NLA_HDRLEN, data, len);
	m->nh.nlmsg_len = end;
	return a;
}

static void put_u32(struct request *m, uint16_t type, uint32_t v)
{
	put(m, type, &v, sizeof(v));
}

static void put_u64(struct request *m, uint16_t type, uint64_t v)
{
	put(m, type, &v, sizeof(v));
}

/* A RANGE nest; START is left out when has_start is false. */
static void put_range(struct request *m, uint16_t type, bool has_start, uint64_t start, uint64_t len)
{
	struct nlattr *nest = put(m, type | NLA_F_NESTED, NULL, 0);

	if (!nest)
		return;
	if (has_start)
		put_u64(m, KEXEC_INTO_AUXOS_RANGE_START, start);
	put_u64(m, KEXEC_INTO_AUXOS_RANGE_LEN, len);
	nest->nla_len = (char *)tail(m) - (char *)nest;
}

static uint64_t get_u64(const struct nlattr *a)
{
	uint64_t v = 0;

	if (a->nla_len >= NLA_HDRLEN + sizeof(v))
		memcpy(&v, (const char *)a + NLA_HDRLEN, sizeof(v));
	return v;
}

static uint32_t get_u32(const struct nlattr *a)
{
	uint32_t v = 0;

	if (a->nla_len >= NLA_HDRLEN + sizeof(v))
		memcpy(&v, (const char *)a + NLA_HDRLEN, sizeof(v));
	return v;
}

#define for_each_attr(a, data, len) \
	for (const struct nlattr *a = (const void *)(data); \
	     (const char *)a + NLA_HDRLEN <= (const char *)(data) + (len) && \
	     a->nla_len >= NLA_HDRLEN && \
	     (const char *)a + a->nla_len <= (const char *)(data) + (len); \
	     a = (const void *)((const char *)a + NLA_ALIGN(a->nla_len)))

typedef void (*reply_fn)(const struct nlattr *attrs, int len, void *arg);

/* Send m and read until its acknowledgement, handing each reply to fn. */
static int transact(struct request *m, reply_fn fn, void *arg)
{
	static char buf[32768];

	if (m->overflow) {
		errno = EMSGSIZE;
		return -1;
	}
	m->nh.nlmsg_seq = ++seq;
	if (send(sock, m, m->nh.nlmsg_len, 0) < 0)
		return -1;
	for (;;) {
		struct sockaddr_nl from;
		socklen_t fromlen = sizeof(from);
		ssize_t n = recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fromlen);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		/* only the kernel (port 0) answers; another socket may send here too */
		if (fromlen < sizeof(from) || from.nl_pid)
			continue;
		for (struct nlmsghdr *nh = (void *)buf; NLMSG_OK(nh, n); nh = NLMSG_NEXT(nh, n)) {
			if (nh->nlmsg_seq != m->nh.nlmsg_seq)
				continue;
			if (nh->nlmsg_type == NLMSG_ERROR) {
				const struct nlmsgerr *e = NLMSG_DATA(nh);

				if (nh->nlmsg_len < NLMSG_LENGTH(sizeof(*e))) {
					errno = EPROTO;
					return -1;
				}
				if (e->error) {
					errno = -e->error;
					return -1;
				}
				return 0;
			}
			if (fn && nh->nlmsg_len >= NLMSG_LENGTH(GENL_HDRLEN))
				fn((const void *)((char *)NLMSG_DATA(nh) + GENL_HDRLEN),
				   nh->nlmsg_len - NLMSG_LENGTH(GENL_HDRLEN), arg);
		}
	}
}

static void family_reply(const struct nlattr *attrs, int len, void *arg)
{
	for_each_attr(a, attrs, len)
		if (a->nla_type == CTRL_ATTR_FAMILY_ID && a->nla_len >= NLA_HDRLEN + 2)
			memcpy(arg, (const char *)a + NLA_HDRLEN, 2);
}

void kia_close(void)
{
	if (sock >= 0)
		close(sock);
	sock = -1;
	family = 0;
}

int kia_open(void)
{
	struct sockaddr_nl addr = { .nl_family = AF_NETLINK };
	static struct request m;

	if (sock < 0) {
		sock = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_GENERIC);
		if (sock < 0)
			return -1;
		if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0)
			goto fail;
	}
	start(&m, GENL_ID_CTRL, CTRL_CMD_GETFAMILY, 1);
	put(&m, CTRL_ATTR_FAMILY_NAME, KEXEC_INTO_AUXOS_GENL_NAME, sizeof(KEXEC_INTO_AUXOS_GENL_NAME));
	family = 0;
	if (transact(&m, family_reply, &family) < 0)
		goto fail;
	if (!family) {
		errno = ENOENT;
		goto fail;
	}
	return 0;
fail:
	{
		int err = errno;

		kia_close();
		errno = err;
	}
	return -1;
}

static void cmd(struct request *m, uint8_t c)
{
	start(m, family, c, KEXEC_INTO_AUXOS_GENL_VERSION);
}

struct plan_answer {
	struct kexec_into_auxos_plan *plan;
	unsigned int dests;
};

/* A RANGE nest's START and LEN. */
static void get_range(const struct nlattr *nest, uint64_t *start, uint64_t *len)
{
	*start = *len = 0;
	for_each_attr(a, (const char *)nest + NLA_HDRLEN, nest->nla_len - NLA_HDRLEN) {
		if (a->nla_type == KEXEC_INTO_AUXOS_RANGE_START)
			*start = get_u64(a);
		else if (a->nla_type == KEXEC_INTO_AUXOS_RANGE_LEN)
			*len = get_u64(a);
	}
}

static void plan_reply(const struct nlattr *attrs, int len, void *arg)
{
	struct plan_answer *ans = arg;
	struct kexec_into_auxos_plan *plan = ans->plan;

	for_each_attr(a, attrs, len) {
		uint64_t start, size;
		uint16_t type = a->nla_type & NLA_TYPE_MASK;

		if (type != KEXEC_INTO_AUXOS_A_DEST && type != KEXEC_INTO_AUXOS_A_RAM)
			continue;
		get_range(a, &start, &size);
		if (type == KEXEC_INTO_AUXOS_A_DEST && ans->dests < plan->count)
			plan->range[ans->dests++].dest = start;
		else if (type == KEXEC_INTO_AUXOS_A_RAM && plan->ram_count < KEXEC_INTO_AUXOS_MAX_RAM) {
			plan->ram[plan->ram_count].start = start;
			plan->ram[plan->ram_count].end = start + size;
			plan->ram_count++;
		}
	}
}

int kia_plan(struct kexec_into_auxos_plan *plan)
{
	static struct request m;
	struct plan_answer ans = { plan, 0 };

	cmd(&m, KEXEC_INTO_AUXOS_CMD_PLAN);
	for (uint32_t i = 0; i < plan->count; i++)
		put_range(&m, KEXEC_INTO_AUXOS_A_DEST, plan->range[i].dest != KEXEC_INTO_AUXOS_DEST_AUTO,
			  plan->range[i].dest, plan->range[i].len);
	for (uint32_t i = 0; i < plan->avoid_count; i++)
		put_range(&m, KEXEC_INTO_AUXOS_A_AVOID, true, plan->avoid[i].start,
			  plan->avoid[i].end - plan->avoid[i].start);
	if (plan->ram_want)
		put_u64(&m, KEXEC_INTO_AUXOS_A_RAM_WANT, plan->ram_want);
	if (plan->flags)
		put_u32(&m, KEXEC_INTO_AUXOS_A_FLAGS, plan->flags);
	plan->ram_count = 0;
	if (transact(&m, plan_reply, &ans) < 0)
		return -1;
	if (ans.dests != plan->count) {
		errno = EPROTO;
		return -1;
	}
	return 0;
}

int kia_segment_fd(const struct kexec_into_auxos_segment *seg, int fd)
{
	static struct request m;

	cmd(&m, KEXEC_INTO_AUXOS_CMD_SEGMENT);
	put_u32(&m, KEXEC_INTO_AUXOS_A_FD, fd);
	put_u64(&m, KEXEC_INTO_AUXOS_A_LEN, seg->len);
	put_u64(&m, KEXEC_INTO_AUXOS_A_ADDR, seg->dest);
	if (seg->bitmap_len) {
		put_u64(&m, KEXEC_INTO_AUXOS_A_BITMAP_REG, seg->bitmap_reg);
		put_u32(&m, KEXEC_INTO_AUXOS_A_BITMAP_LEN, seg->bitmap_len);
		if (seg->shared_reg)
			put_u32(&m, KEXEC_INTO_AUXOS_A_SHARED_REG, seg->shared_reg);
	}
	if (seg->initrd_start) {
		put_u64(&m, KEXEC_INTO_AUXOS_A_INITRD_START, seg->initrd_start);
		put_u64(&m, KEXEC_INTO_AUXOS_A_INITRD_END, seg->initrd_end);
	}
	return transact(&m, NULL, NULL);
}

int kia_segment(const struct kexec_into_auxos_segment *seg, const void *data)
{
	int fd = syscall(SYS_memfd_create, "kexec-into-auxos", MFD_CLOEXEC);
	int r = -1;

	if (fd < 0)
		return -1;
	for (uint64_t done = 0; done < seg->len;) {
		ssize_t n = write(fd, (const char *)data + done, seg->len - done);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			goto out;
		done += n;
	}
	r = kia_segment_fd(seg, fd);
out:
	{
		int err = errno;

		close(fd);
		errno = err;
	}
	return r;
}

int kia_arm(uint64_t entry, uint64_t dtb)
{
	static struct request m;

	cmd(&m, KEXEC_INTO_AUXOS_CMD_ARM);
	put_u64(&m, KEXEC_INTO_AUXOS_A_ENTRY, entry);
	put_u64(&m, KEXEC_INTO_AUXOS_A_DTB, dtb);
	return transact(&m, NULL, NULL);
}

int kia_disarm(void)
{
	static struct request m;

	cmd(&m, KEXEC_INTO_AUXOS_CMD_DISARM);
	return transact(&m, NULL, NULL);
}

struct reserved_answer {
	uint64_t *base, *size;
};

static void reserved_reply(const struct nlattr *attrs, int len, void *arg)
{
	struct reserved_answer *ans = arg;

	for_each_attr(a, attrs, len) {
		if (a->nla_type == KEXEC_INTO_AUXOS_A_ADDR)
			*ans->base = get_u64(a);
		else if (a->nla_type == KEXEC_INTO_AUXOS_A_LEN)
			*ans->size = get_u64(a);
	}
}

int kia_reserved(const char *name, uint64_t *base, uint64_t *size)
{
	static struct request m;
	struct reserved_answer ans = { base, size };

	cmd(&m, KEXEC_INTO_AUXOS_CMD_RESERVED);
	put(&m, KEXEC_INTO_AUXOS_A_NAME, name, strlen(name) + 1);
	*base = *size = 0;
	return transact(&m, reserved_reply, &ans);
}

static void state_reply(const struct nlattr *attrs, int len, void *arg)
{
	for_each_attr(a, attrs, len)
		if (a->nla_type == KEXEC_INTO_AUXOS_A_STATE)
			*(uint32_t *)arg = get_u32(a);
}

int kia_state(uint32_t *state)
{
	static struct request m;

	cmd(&m, KEXEC_INTO_AUXOS_CMD_GET);
	*state = KEXEC_INTO_AUXOS_STATE_IDLE;
	return transact(&m, state_reply, state);
}
