// SPDX-License-Identifier: GPL-2.0
/*
 * kexec-into-auxos: the kexec-auxos generic netlink family. A loader
 * declares a plan, sends each segment as a file descriptor and arms; only
 * the socket that declared the plan may add to it, and closing that socket
 * before arming drops it.
 */
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/netlink.h>
#include <linux/slab.h>
#include <net/genetlink.h>
#include <net/sock.h>
#include "kexec-into-auxos-internal.h"

static const struct nla_policy range_policy[KEXEC_INTO_AUXOS_RANGE_MAX + 1] = {
	[KEXEC_INTO_AUXOS_RANGE_START] = { .type = NLA_U64 },
	[KEXEC_INTO_AUXOS_RANGE_LEN] = { .type = NLA_U64 },
};

static const struct nla_policy attr_policy[KEXEC_INTO_AUXOS_A_MAX + 1] = {
	[KEXEC_INTO_AUXOS_A_DEST] = NLA_POLICY_NESTED(range_policy),
	[KEXEC_INTO_AUXOS_A_AVOID] = NLA_POLICY_NESTED(range_policy),
	[KEXEC_INTO_AUXOS_A_RAM_WANT] = { .type = NLA_U64 },
	[KEXEC_INTO_AUXOS_A_FLAGS] = { .type = NLA_U32 },
	[KEXEC_INTO_AUXOS_A_RAM] = { .type = NLA_REJECT },
	[KEXEC_INTO_AUXOS_A_FD] = { .type = NLA_U32 },
	[KEXEC_INTO_AUXOS_A_LEN] = { .type = NLA_U64 },
	[KEXEC_INTO_AUXOS_A_ADDR] = { .type = NLA_U64 },
	[KEXEC_INTO_AUXOS_A_BITMAP_REG] = { .type = NLA_U64 },
	[KEXEC_INTO_AUXOS_A_BITMAP_LEN] = { .type = NLA_U32 },
	[KEXEC_INTO_AUXOS_A_ENTRY] = { .type = NLA_U64 },
	[KEXEC_INTO_AUXOS_A_DTB] = { .type = NLA_U64 },
	[KEXEC_INTO_AUXOS_A_NAME] = { .type = NLA_NUL_STRING, .len = 63 },
	[KEXEC_INTO_AUXOS_A_STATE] = { .type = NLA_REJECT },
	[KEXEC_INTO_AUXOS_A_INITRD_START] = { .type = NLA_U64 },
	[KEXEC_INTO_AUXOS_A_INITRD_END] = { .type = NLA_U64 },
	[KEXEC_INTO_AUXOS_A_SHARED_REG] = { .type = NLA_U32 },
};

static u64 attr_u64(struct genl_info *info, int attr)
{
	return info->attrs[attr] ? nla_get_u64(info->attrs[attr]) : 0;
}

static u32 attr_u32(struct genl_info *info, int attr)
{
	return info->attrs[attr] ? nla_get_u32(info->attrs[attr]) : 0;
}

/* A RANGE nest: LEN is required, START is optional (*has_start says). */
static int parse_range(const struct nlattr *nla, u64 *start, u64 *len, bool *has_start)
{
	struct nlattr *tb[KEXEC_INTO_AUXOS_RANGE_MAX + 1];
	int r = nla_parse_nested(tb, KEXEC_INTO_AUXOS_RANGE_MAX, nla, range_policy, NULL);

	if (r)
		return r;
	if (!tb[KEXEC_INTO_AUXOS_RANGE_LEN])
		return -EINVAL;
	*len = nla_get_u64(tb[KEXEC_INTO_AUXOS_RANGE_LEN]);
	*has_start = tb[KEXEC_INTO_AUXOS_RANGE_START];
	*start = *has_start ? nla_get_u64(tb[KEXEC_INTO_AUXOS_RANGE_START]) : 0;
	return 0;
}

static int put_range(struct sk_buff *msg, int attr, u64 start, u64 len)
{
	struct nlattr *nest = nla_nest_start(msg, attr);

	if (!nest ||
	    nla_put_u64_64bit(msg, KEXEC_INTO_AUXOS_RANGE_START, start, KEXEC_INTO_AUXOS_RANGE_PAD) ||
	    nla_put_u64_64bit(msg, KEXEC_INTO_AUXOS_RANGE_LEN, len, KEXEC_INTO_AUXOS_RANGE_PAD))
		return -EMSGSIZE;
	nla_nest_end(msg, nest);
	return 0;
}

/* The repeated DEST and AVOID nests of a CMD_PLAN, in order. */
static int parse_plan(struct genl_info *info, struct kexec_into_auxos_plan *plan)
{
	const struct nlattr *nla;
	int rem;

	plan->ram_want = attr_u64(info, KEXEC_INTO_AUXOS_A_RAM_WANT);
	plan->flags = attr_u32(info, KEXEC_INTO_AUXOS_A_FLAGS);
	nlmsg_for_each_attr(nla, info->nlhdr, GENL_HDRLEN, rem) {
		u64 start, len;
		bool has_start;
		int r;

		if (nla_type(nla) != KEXEC_INTO_AUXOS_A_DEST &&
		    nla_type(nla) != KEXEC_INTO_AUXOS_A_AVOID)
			continue;
		r = parse_range(nla, &start, &len, &has_start);
		if (r)
			return r;
		if (nla_type(nla) == KEXEC_INTO_AUXOS_A_DEST) {
			if (plan->count == KEXEC_INTO_AUXOS_MAX_SEGMENTS)
				return -EINVAL;
			plan->range[plan->count].dest = has_start ? start : KEXEC_INTO_AUXOS_DEST_AUTO;
			plan->range[plan->count].len = len;
			plan->count++;
			continue;
		}
		if (!has_start || plan->avoid_count == KEXEC_INTO_AUXOS_MAX_AVOID ||
		    start + len < start)
			return -EINVAL;
		plan->avoid[plan->avoid_count].start = start;
		plan->avoid[plan->avoid_count].end = start + len;
		plan->avoid_count++;
	}
	return 0;
}

static int plan_reply(struct genl_info *info, const struct kexec_into_auxos_plan *plan)
{
	struct sk_buff *msg = genlmsg_new(NLMSG_DEFAULT_SIZE, GFP_KERNEL);
	void *hdr;

	if (!msg)
		return -ENOMEM;
	hdr = genlmsg_put_reply(msg, info, &kexec_into_auxos_genl, 0, KEXEC_INTO_AUXOS_CMD_PLAN);
	if (!hdr)
		goto too_big;
	for (unsigned int i = 0; i < plan->count; i++)
		if (put_range(msg, KEXEC_INTO_AUXOS_A_DEST, plan->range[i].dest, plan->range[i].len))
			goto too_big;
	for (unsigned int i = 0; i < plan->ram_count; i++)
		if (put_range(msg, KEXEC_INTO_AUXOS_A_RAM, plan->ram[i].start,
			      plan->ram[i].end - plan->ram[i].start))
			goto too_big;
	genlmsg_end(msg, hdr);
	return genlmsg_reply(msg, info);
too_big:
	nlmsg_free(msg);
	return -EMSGSIZE;
}

/*
 * A failed step leaves nothing half built, but only the plan's own socket
 * (or a PLAN that found none) may tear it down: another sender's bad
 * request must not free someone else's plan. Called with the lock held.
 */
static int finish(int r, u8 cmd, struct sock *sender)
{
	if (r && !armed && (plan_owner == sender || (cmd == KEXEC_INTO_AUXOS_CMD_PLAN && !plan_owner)))
		free_all();
	mutex_unlock(&kexec_into_auxos_lock);
	return r;
}

static int genl_plan(struct sk_buff *skb, struct genl_info *info)
{
	struct kexec_into_auxos_plan *plan = kzalloc(sizeof(*plan), GFP_KERNEL);
	int r;

	if (!plan)
		return -ENOMEM;
	r = parse_plan(info, plan);
	if (r) {
		kfree(plan);
		return r;
	}
	mutex_lock(&kexec_into_auxos_lock);
	r = set_plan(plan);
	if (!r) {
		sock_hold(NETLINK_CB(skb).sk);
		plan_owner = NETLINK_CB(skb).sk;
		WRITE_ONCE(plan_owner_portid, info->snd_portid);
		r = plan_reply(info, plan);
	}
	kfree(plan);
	return finish(r, KEXEC_INTO_AUXOS_CMD_PLAN, NETLINK_CB(skb).sk);
}

static int genl_segment(struct sk_buff *skb, struct genl_info *info)
{
	struct kexec_into_auxos_segment seg = {
		.len = attr_u64(info, KEXEC_INTO_AUXOS_A_LEN),
		.dest = attr_u64(info, KEXEC_INTO_AUXOS_A_ADDR),
		.bitmap_reg = attr_u64(info, KEXEC_INTO_AUXOS_A_BITMAP_REG),
		.bitmap_len = attr_u32(info, KEXEC_INTO_AUXOS_A_BITMAP_LEN),
		.shared_reg = attr_u32(info, KEXEC_INTO_AUXOS_A_SHARED_REG),
		.initrd_start = attr_u64(info, KEXEC_INTO_AUXOS_A_INITRD_START),
		.initrd_end = attr_u64(info, KEXEC_INTO_AUXOS_A_INITRD_END),
	};
	struct file *src;
	int r;

	if (!info->attrs[KEXEC_INTO_AUXOS_A_FD] || !info->attrs[KEXEC_INTO_AUXOS_A_LEN] ||
	    !info->attrs[KEXEC_INTO_AUXOS_A_ADDR])
		return -EINVAL;
	src = fget(nla_get_u32(info->attrs[KEXEC_INTO_AUXOS_A_FD]));
	if (!src)
		return -EBADF;
	/*
	 * Only a regular file (a memfd is one): a pipe, socket or device could
	 * block the read forever with the lock held. kernel_read() warns on a
	 * file that cannot be read this way.
	 */
	if (!S_ISREG(file_inode(src)->i_mode) ||
	    !(src->f_mode & FMODE_READ) || !(src->f_mode & FMODE_CAN_READ) ||
	    !src->f_op->read_iter || src->f_op->read) {
		fput(src);
		return -EBADF;
	}
	mutex_lock(&kexec_into_auxos_lock);
	if (!plan_owner || plan_owner != NETLINK_CB(skb).sk)
		r = -EPERM;
	else
		r = add_segment(&seg, src);
	fput(src);
	return finish(r, KEXEC_INTO_AUXOS_CMD_SEGMENT, NETLINK_CB(skb).sk);
}

static int genl_arm(struct sk_buff *skb, struct genl_info *info)
{
	struct kexec_into_auxos_arm req = {
		.entry = attr_u64(info, KEXEC_INTO_AUXOS_A_ENTRY),
		.dtb = attr_u64(info, KEXEC_INTO_AUXOS_A_DTB),
	};
	int r;

	if (!info->attrs[KEXEC_INTO_AUXOS_A_ENTRY] || !info->attrs[KEXEC_INTO_AUXOS_A_DTB])
		return -EINVAL;
	mutex_lock(&kexec_into_auxos_lock);
	if (!plan_owner || plan_owner != NETLINK_CB(skb).sk)
		r = -EPERM;
	else
		r = do_arm(&req);
	return finish(r, KEXEC_INTO_AUXOS_CMD_ARM, NETLINK_CB(skb).sk);
}

static int genl_disarm(struct sk_buff *skb, struct genl_info *info)
{
	mutex_lock(&kexec_into_auxos_lock);
	free_all();
	pr_info("kexec-into-auxos: disarmed\n");
	mutex_unlock(&kexec_into_auxos_lock);
	return 0;
}

static int genl_reserved(struct sk_buff *skb, struct genl_info *info)
{
	struct kexec_into_auxos_reserved rsv = { 0 };
	struct sk_buff *msg;
	void *hdr;
	int r;

	if (!info->attrs[KEXEC_INTO_AUXOS_A_NAME])
		return -EINVAL;
	nla_strscpy(rsv.name, info->attrs[KEXEC_INTO_AUXOS_A_NAME], sizeof(rsv.name));
	r = lookup_reserved(&rsv);
	if (r)
		return r;
	msg = genlmsg_new(NLMSG_DEFAULT_SIZE, GFP_KERNEL);
	if (!msg)
		return -ENOMEM;
	hdr = genlmsg_put_reply(msg, info, &kexec_into_auxos_genl, 0, KEXEC_INTO_AUXOS_CMD_RESERVED);
	if (!hdr ||
	    nla_put_u64_64bit(msg, KEXEC_INTO_AUXOS_A_ADDR, rsv.base, KEXEC_INTO_AUXOS_A_PAD) ||
	    nla_put_u64_64bit(msg, KEXEC_INTO_AUXOS_A_LEN, rsv.size, KEXEC_INTO_AUXOS_A_PAD)) {
		nlmsg_free(msg);
		return -EMSGSIZE;
	}
	genlmsg_end(msg, hdr);
	return genlmsg_reply(msg, info);
}

static int genl_get(struct sk_buff *skb, struct genl_info *info)
{
	struct sk_buff *msg = genlmsg_new(NLMSG_DEFAULT_SIZE, GFP_KERNEL);
	u32 state;
	void *hdr;

	if (!msg)
		return -ENOMEM;
	mutex_lock(&kexec_into_auxos_lock);
	if (armed)
		state = KEXEC_INTO_AUXOS_STATE_ARMED;
	else if (range_count || !list_empty(&owned_pages))
		state = KEXEC_INTO_AUXOS_STATE_PLANNED;
	else
		state = KEXEC_INTO_AUXOS_STATE_IDLE;
	mutex_unlock(&kexec_into_auxos_lock);
	hdr = genlmsg_put_reply(msg, info, &kexec_into_auxos_genl, 0, KEXEC_INTO_AUXOS_CMD_GET);
	if (!hdr || nla_put_u32(msg, KEXEC_INTO_AUXOS_A_STATE, state)) {
		nlmsg_free(msg);
		return -EMSGSIZE;
	}
	genlmsg_end(msg, hdr);
	return genlmsg_reply(msg, info);
}

/* the family is init_net only; a passed socket must not leak the map */
static int genl_pre_doit(const struct genl_split_ops *ops, struct sk_buff *skb,
			 struct genl_info *info)
{
	return netlink_capable(skb, CAP_SYS_ADMIN) ? 0 : -EPERM;
}

static const struct genl_small_ops kexec_into_auxos_genl_ops[] = {
	{ .cmd = KEXEC_INTO_AUXOS_CMD_PLAN, .doit = genl_plan },
	{ .cmd = KEXEC_INTO_AUXOS_CMD_SEGMENT, .doit = genl_segment },
	{ .cmd = KEXEC_INTO_AUXOS_CMD_ARM, .doit = genl_arm },
	{ .cmd = KEXEC_INTO_AUXOS_CMD_DISARM, .doit = genl_disarm },
	{ .cmd = KEXEC_INTO_AUXOS_CMD_RESERVED, .doit = genl_reserved },
	{ .cmd = KEXEC_INTO_AUXOS_CMD_GET, .doit = genl_get },
};

/*
 * parallel_ops: a segment reads tens of MiB while the module's own lock is
 * held; the global genetlink lock must not be held across that.
 */
struct genl_family kexec_into_auxos_genl = {
	.name = KEXEC_INTO_AUXOS_GENL_NAME,
	.version = KEXEC_INTO_AUXOS_GENL_VERSION,
	.maxattr = KEXEC_INTO_AUXOS_A_MAX,
	.policy = attr_policy,
	.parallel_ops = true,
	.pre_doit = genl_pre_doit,
	.small_ops = kexec_into_auxos_genl_ops,
	.n_small_ops = ARRAY_SIZE(kexec_into_auxos_genl_ops),
	.resv_start_op = KEXEC_INTO_AUXOS_CMD_PLAN,
	.module = THIS_MODULE,
};

/*
 * Closing the socket a plan came through before arming drops that plan.
 * netlink_release() frees the port before it notifies, so a new socket may
 * hold the same port by now: only the owner, orphaned (SOCK_DEAD) before
 * the notifier runs, is the one being released.
 */
static int kexec_into_auxos_netlink_event(struct notifier_block *nb, unsigned long event, void *ptr)
{
	struct netlink_notify *n = ptr;

	if (event != NETLINK_URELEASE || n->protocol != NETLINK_GENERIC ||
	    !net_eq(n->net, &init_net) || !n->portid ||
	    READ_ONCE(plan_owner_portid) != n->portid)
		return NOTIFY_DONE;
	mutex_lock(&kexec_into_auxos_lock);
	if (!armed && plan_owner && plan_owner_portid == n->portid &&
	    sock_flag(plan_owner, SOCK_DEAD))
		free_all();
	mutex_unlock(&kexec_into_auxos_lock);
	return NOTIFY_DONE;
}

struct notifier_block kexec_into_auxos_netlink_nb = {
	.notifier_call = kexec_into_auxos_netlink_event,
};
