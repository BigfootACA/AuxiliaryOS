// SPDX-License-Identifier: GPL-2.0
/*
 * libauxkexec-load: stage AuxOS for the kexec-into-auxos module, from a rooted
 * Android, over its kexec-auxos generic netlink family.
 *
 * It edits the tree's /chosen (bootargs, initrd range; this boot's seeds,
 * EFI and crash-kernel pointers dropped), places the payloads the way the
 * bootloader does, checks every destination against the tree's memory and
 * reserved regions, then declares, streams and arms. A dynamic
 * reserved-memory node it cannot place is refused, not guessed. The jump
 * itself is a framework reboot: `svc power reboot kexec-into-auxos`.
 *
 * Split out of utils/android-kexec/auxkexec-load.c: the logic is unchanged,
 * its state lives in one struct per call, and its output goes to a callback.
 * The initramfs is optional: without one, /chosen gets no initrd range.
 *
 * This file holds the log, the options and akl_load()'s steps; the parts of
 * the work are listed in akl-internal.h.
 */
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <libfdt.h>
#include "akl-internal.h"
#include "kexec-into-auxos-policy.h"

void akl_vlog(akl_log_fn log, void *ctx, enum akl_level level, const char *fmt, va_list ap)
{
	char msg[2048];

	vsnprintf(msg, sizeof(msg), fmt, ap);
	if (log)
		log(ctx, level, msg);
}

void akl_logf(akl_log_fn log, void *ctx, enum akl_level level, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	akl_vlog(log, ctx, level, fmt, ap);
	va_end(ap);
}

const char *akl_version(void)
{
	return AKL_VERSION;
}

void akl_options_init(struct akl_options *o)
{
	memset(o, 0, sizeof(*o));
	o->device = NULL;	/* unused: the module is reached over netlink */
	o->cma_dir = "/sys/kernel/debug/cma";
	o->bufinfo = "/sys/kernel/debug/dma_buf/bufinfo";
	o->iomem = "/proc/iomem";
	o->proc_cmdline = "/proc/cmdline";
	o->proc_bootconfig = "/proc/bootconfig";
	o->adb_keys = "/data/misc/adb/adb_keys";
	o->keys[0] = "androidboot.serialno";
	o->keys[1] = "androidboot.slot_suffix";
	o->keys[2] = "msm_drm.dsi_display0";
	o->keys[3] = "mem";
	o->key_count = 4;
	o->image_addr = 0xa8200000ULL;
	o->initramfs_limit = 0xb8000000ULL;
}

int akl_disarm(const char *device, akl_log_fn log, void *ctx)
{
	int r = AKL_OK;

	if (kia_open() < 0 || kia_disarm() < 0) {
		akl_logf(log, ctx, AKL_ERROR, "disarm: %s", strerror(errno));
		r = AKL_FAIL;
	} else {
		akl_logf(log, ctx, AKL_INFO, "disarmed");
	}
	kia_close();
	return r;
}

int akl_validate_cmdline(const char *cmdline)
{
	return kexec_auxos_bad_cmdline(cmdline) ? AKL_USAGE : AKL_OK;
}

int akl_validate_app_cmdline(const char *cmdline)
{
	return akl_validate_cmdline(cmdline) == AKL_OK && kexec_auxos_has_readonly_token(cmdline) ?
		AKL_OK : AKL_USAGE;
}

int akl_validate_loader_cmdline(const char *cmdline, bool require_readonly)
{
	return require_readonly ? akl_validate_app_cmdline(cmdline) : akl_validate_cmdline(cmdline);
}

int akl_verify_file_digest(const char *path, const char *sha256, uint32_t owner)
{
	void *data = NULL;
	size_t len = 0;
	int r;

	if (!akl_hex_is_sha256(sha256))
		return AKL_USAGE;
	r = akl_read_file(path, &data, &len, (uid_t)owner);
	if (r) {
		free(data);
		return AKL_FAIL;
	}
	r = akl_verify_sha256(data, len, sha256) ? AKL_FAIL : AKL_OK;
	free(data);
	return r;
}

int akl_load(const struct akl_options *o, akl_log_fn log, void *ctx)
{
	static const struct blob no_initrd = { NULL, 0 };
	struct blob image = { 0 }, initrd = no_initrd, tree = { 0 };
	struct kexec_into_auxos_plan *plan = NULL;
	const char *tree_path = live_tree_path();
	uint64_t image_addr = o->image_addr, image_size = 0, initrd_addr = 0, dtb_addr = 0;
	bool auto_place = o->auto_place, armed = false;
	size_t bitmap_reg = 0, shared_reg = 0;
	size_t full_room = 0;
	size_t bufsize;
	int r, chosen, fd = -1, kfd = -1, ret = AKL_FAIL;
	char *cmdline = NULL;
	void *fdt = NULL;
	struct akl *a;

	a = calloc(1, sizeof(*a));
	if (!a) {
		akl_logf(log, ctx, AKL_ERROR, "out of memory");
		return AKL_FAIL;
	}
	a->log = log;
	a->ctx = ctx;
	a->o = o;
	a->file_owner = o->file_owner ? (uid_t)o->file_owner : geteuid();
	if (!o->cmdline || !o->image) {
		err(a, "the command line and the Image are required");
		ret = AKL_USAGE;
		goto out;
	}
	if (o->ram_mb && !auto_place) {
		err(a, "-r needs -a auto");
		ret = AKL_USAGE;
		goto out;
	}
	if (o->full_mem && (!auto_place || o->ram_mb)) {
		err(a, "-R needs -a auto and no -r");
		ret = AKL_USAGE;
		goto out;
	}
	if (o->ram_mb > (UINT64_MAX >> 20)) {
		err(a, "-r value overflows 64-bit byte size");
		ret = AKL_USAGE;
		goto out;
	}
	if (auto_place && !o->ram_mb && !o->full_mem) {
		err(a, "-a auto needs -r or -R");
		ret = AKL_USAGE;
		goto out;
	}
	if ((r = read_blob(o->image, &image, a->file_owner)) ||
	    (o->initramfs && (r = read_blob(o->initramfs, &initrd, a->file_owner))) ||
	    (r = read_blob(tree_path, &tree, akl_system_owner()))) {
		err(a, "read an image file: %s", strerror(-r));
		goto out;
	}
	if (!o->image_sha256 || !akl_hex_is_sha256(o->image_sha256) ||
	    (o->initramfs && (!o->initramfs_sha256 || !akl_hex_is_sha256(o->initramfs_sha256)))) {
		err(a, "missing or invalid image digest metadata");
		ret = AKL_USAGE;
		goto out;
	}
	if (akl_verify_sha256(image.data, image.len, o->image_sha256)) {
		err(a, "an image sha256 mismatch");
		goto out;
	}
	if (o->initramfs && akl_verify_sha256(initrd.data, initrd.len, o->initramfs_sha256)) {
		err(a, "an initramfs sha256 mismatch");
		goto out;
	}
	if (o->initramfs && !initrd.len) {
		err(a, "%s: the initramfs is empty", o->initramfs);
		goto out;
	}
	if (o->adb_keys && strcmp(o->adb_keys, "none") &&
	    append_adb_keys(a, &initrd, o->adb_keys))
		goto out;

	cmdline = calloc(1, 4096);
	if (!cmdline || build_cmdline(a, cmdline, 4096))
		goto out;
	if (akl_validate_loader_cmdline(cmdline, o->require_readonly) != AKL_OK) {
		err(a, "command line contains forbidden debug/verbose, loglevel, or readonly tokens");
		ret = AKL_USAGE;
		goto out;
	}

	{
		/*
		 * Placed by the module at a 4 MB aligned base, so text_offset must
		 * be 0; the placed address is checked again once known.
		 */
		const char *why = image.len >= 16 && auto_place && le64_at(&image, 8) ?
			"-a auto needs text_offset 0" :
			check_image(&image, auto_place ? 0 : image_addr, &image_size);

		if (why) {
			err(a, "%s: %s", o->image, why);
			goto out;
		}
	}

	/* the tree: /chosen gets this boot's command line and initramfs */
	if (o->full_mem)
		full_room = bitmap_room(o->iomem);
	bufsize = tree.len + 64 * 1024 + full_room + KEXEC_INTO_AUXOS_SHARED_BYTES;
	fdt = calloc(1, bufsize);
	if (!fdt || tree.len < sizeof(struct fdt_header) || fdt_check_header(tree.data) ||
	    fdt_totalsize(tree.data) > tree.len || fdt_check_full(tree.data, tree.len) ||
	    fdt_open_into(tree.data, fdt, bufsize)) {
		err(a, "the tree is not a valid FDT");
		goto out;
	}
	if (strcmp(o->bufinfo, "none")) {
		r = secure_buffers(o->bufinfo);
		if (r < 0) {
			err(a, "%s: %s", o->bufinfo, strerror(-r));
			goto out;
		}
		if (r > 0) {
			err(a, "%d secure-heap buffers are live: their memory is lent away; not arming", r);
			goto out;
		}
	}
	kfd = kia_open();
	if (pin_dynamic_regions(a, fdt, kfd) < 0) {
		err(a, "cannot pin the dynamic reserved-memory nodes");
		goto out;
	}
	if (unplaced_dynamic_regions(a, fdt)) {
		err(a, "not arming: AuxOS would place those nodes anew over memory Android may have lent away");
		goto out;
	}
	if (collect_regions(a, fdt) < 0) {
		err(a, "FDT memory or reserved-memory range overflows");
		goto out;
	}
	if (strcmp(o->iomem, "none") && reserve_gaps(a, fdt) < 0) {
		err(a, "cannot reserve the gaps Android left");
		goto out;
	}
	if (auto_place) {
		/* placeholders of the final size, filled in once the module places */
		image_addr = initrd_addr = dtb_addr = 0;
	} else {
		if (initrd.len > o->initramfs_limit) {
			err(a, "initramfs does not fit below initramfs limit");
			goto out;
		}
		initrd_addr = initrd.len ? ALIGN_DOWN(o->initramfs_limit - initrd.len, SZ_4K) :
					   o->initramfs_limit;
	}
	chosen = fdt_path_offset(fdt, "/chosen");
	if (chosen < 0)
		chosen = fdt_add_subnode(fdt, 0, "chosen");
	if (chosen < 0 ||
	    fdt_setprop_string(fdt, chosen, "bootargs", cmdline) ||
	    set_initrd(fdt, chosen, initrd_addr, initrd.len)) {
		err(a, "cannot edit /chosen");
		goto out;
	}
	sanitize_chosen(fdt, chosen);
	fdt_pack(fdt);
	/*
	 * The tree goes in the 2 MB block below the initramfs's own: destination
	 * pages the module has to take from the allocator are claimed one
	 * pageblock-aligned run at a time, and a second claim cannot share a
	 * pageblock with a first.
	 */
	if (fdt_totalsize(fdt) > SZ_2M) {
		err(a, "the tree is larger than 2 MB");
		goto out;
	}
	if (!auto_place) {
		uint64_t initrd_block = ALIGN_DOWN(initrd_addr, SZ_2M);

		if (initrd_block < SZ_2M) {
			err(a, "no 2 MB block below initramfs for tree");
			goto out;
		}
		dtb_addr = initrd_block - SZ_2M;
	}
	info(a, "bootargs  %s", cmdline);
	info(a, "regions   %d memory, %d reserved", a->memory_count, a->reserved_count);
	if (auto_place && o->dry_run) {
		info(a, "Image     %#" PRIx64 " bytes, file %zu bytes", image_size, image.len);
		if (initrd.len)
			info(a, "initramfs %#zx bytes", initrd.len);
		else
			info(a, "initramfs none");
		info(a, "tree      %#x bytes", fdt_totalsize(fdt));
		info(a, "placement: by the module when arming");
	} else if (!auto_place && check_plan(a, image_addr, image_size, initrd_addr, initrd.len,
					     dtb_addr, fdt_totalsize(fdt))) {
		goto out;
	}
	if (o->out_tree && write_tree(a, o->out_tree, fdt))
		goto out;
	if (o->dry_run) {
		info(a, "plan OK (dry run)");
		ret = AKL_OK;
		goto out;
	}

	if (kia_open() < 0) {
		err(a, "the kexec-into-auxos module: %s", strerror(errno));
		goto out;
	}
	fd = 0;
	plan = calloc(1, sizeof(*plan));	/* large: not on the stack */
	if (!plan)
		goto out;

	/* range 0 the Image, then the initramfs when there is one, last the tree */
	{
		unsigned int n = 0;
		uint64_t fdt_size = fdt_totalsize(fdt);

		if (image_size > UINT64_MAX - (SZ_4K - 1) ||
		    initrd.len > UINT64_MAX - (SZ_4K - 1) ||
		    fdt_size > UINT64_MAX - (SZ_4K - 1)) {
			err(a, "payload length overflows page alignment");
			goto out;
		}
		plan->range[n].dest = auto_place ? KEXEC_INTO_AUXOS_DEST_AUTO : image_addr;
		plan->range[n++].len = ALIGN_UP(image_size, SZ_4K);
		if (initrd.len) {
			plan->range[n].dest = auto_place ? KEXEC_INTO_AUXOS_DEST_AUTO : initrd_addr;
			plan->range[n++].len = ALIGN_UP(initrd.len, SZ_4K);
		}
		plan->range[n].dest = auto_place ? KEXEC_INTO_AUXOS_DEST_AUTO : dtb_addr;
		plan->range[n++].len = ALIGN_UP(fdt_size, SZ_4K);
		plan->count = n;
	}
#define TREE_RANGE (plan->count - 1)
	if (o->ram_mb) {
		/* room for the rewritten /memory */
		if (o->ram_mb > (UINT64_MAX >> 20) ||
		    plan->range[TREE_RANGE].len > UINT64_MAX - RAM_TREE_SLACK) {
			err(a, "RAM plan size overflows");
			goto out;
		}
		plan->range[TREE_RANGE].len += RAM_TREE_SLACK;
		plan->ram_want = o->ram_mb << 20;
	}
	if (o->full_mem) {
		uint64_t extra;

		/* room for the handover marker and the unusable-memory bitmap */
		if (full_room > UINT64_MAX - KEXEC_INTO_AUXOS_SHARED_BYTES - 512 - (SZ_4K - 1)) {
			err(a, "full-memory bitmap room overflows");
			goto out;
		}
		extra = ALIGN_UP(full_room + KEXEC_INTO_AUXOS_SHARED_BYTES + 512, SZ_4K);
		if (plan->range[TREE_RANGE].len > UINT64_MAX - extra) {
			err(a, "tree plan size overflows");
			goto out;
		}
		plan->range[TREE_RANGE].len += extra;
		plan->flags |= KEXEC_INTO_AUXOS_PLAN_FULL_MEM;
		/* a long-running Android has no run left for the Image: place at the jump */
		if (auto_place)
			plan->flags |= KEXEC_INTO_AUXOS_PLAN_LATE;
	}
	if (auto_place) {
		/* the module places each range clear of the new tree's reservations */
		if (a->reserved_count > KEXEC_INTO_AUXOS_MAX_AVOID) {
			err(a, "%d reservations; the module takes %d to avoid",
			    a->reserved_count, KEXEC_INTO_AUXOS_MAX_AVOID);
			goto out;
		}
		plan->avoid_count = a->reserved_count;
		for (int i = 0; i < a->reserved_count; i++) {
			plan->avoid[i].start = a->reserved[i].start;
			plan->avoid[i].end = a->reserved[i].end;
		}
	}
	if (kia_plan(plan) < 0) {
		err(a, "plan: %s", strerror(errno));
		goto out;
	}
	armed = true;	/* the module holds a plan: disarm on any failure */
	if (auto_place) {
		const char *why;

		image_addr = plan->range[0].dest;
		if (initrd.len)
			initrd_addr = plan->range[1].dest;
		dtb_addr = plan->range[TREE_RANGE].dest;
		/* stand-ins until the jump, which places the Image 2 MB aligned */
		why = check_image(&image, plan->flags & KEXEC_INTO_AUXOS_PLAN_LATE ? 0 : image_addr,
				  &image_size);
		if (why) {
			err(a, "the placed Image at %#" PRIx64 ": %s", image_addr, why);
			goto out;
		}
		chosen = fdt_path_offset(fdt, "/chosen");
		if (chosen < 0 ||
		    (initrd.len &&
		     (initrd.len > UINT64_MAX - initrd_addr ||
		      fdt_setprop_inplace_u64(fdt, chosen, "linux,initrd-start", initrd_addr) ||
		      fdt_setprop_inplace_u64(fdt, chosen, "linux,initrd-end", initrd_addr + initrd.len)))) {
			err(a, "cannot place the initramfs in /chosen");
			goto out;
		}
		if (o->ram_mb && (restrict_memory(a, fdt, bufsize, plan) ||
				  ALIGN_UP(fdt_totalsize(fdt), SZ_4K) > plan->range[TREE_RANGE].len)) {
			err(a, "cannot rewrite /memory to the claimed RAM");
			goto out;
		}
		if (o->full_mem && (full_memory(fdt, bufsize, full_room, &bitmap_reg, &shared_reg) ||
				    ALIGN_UP(fdt_totalsize(fdt), SZ_4K) > plan->range[TREE_RANGE].len)) {
			err(a, "cannot make room for the full memory map");
			goto out;
		}
		if (o->full_mem)
			info(a, "memory    kept; unusable-memory bitmap %zu bytes at tree offset %#zx, filled in at the jump",
			     full_room, bitmap_reg);
		/* stand-in addresses name no memory: the module checks at the jump */
		if ((!(plan->flags & KEXEC_INTO_AUXOS_PLAN_LATE) &&
		     check_plan(a, image_addr, image_size, initrd_addr, initrd.len,
				dtb_addr, fdt_totalsize(fdt))) ||
		    (o->out_tree && write_tree(a, o->out_tree, fdt)))
			goto out;
		if (plan->flags & KEXEC_INTO_AUXOS_PLAN_LATE)
			info(a, "placement at the jump: Image, initramfs and tree");
	}
	{
		struct kexec_into_auxos_segment segs[KEXEC_INTO_AUXOS_MAX_SEGMENTS];
		const void *data[KEXEC_INTO_AUXOS_MAX_SEGMENTS];
		unsigned int n = 0;

		memset(segs, 0, sizeof(segs));
		data[n] = image.data;
		segs[n++] = (struct kexec_into_auxos_segment){ .len = image.len, .dest = image_addr };
		if (initrd.len) {
			data[n] = initrd.data;
			segs[n++] = (struct kexec_into_auxos_segment){ .len = initrd.len, .dest = initrd_addr };
		}
		data[n] = fdt;
		segs[n++] = (struct kexec_into_auxos_segment){ .len = fdt_totalsize(fdt),
						       .dest = dtb_addr, .bitmap_reg = bitmap_reg,
						       .bitmap_len = o->full_mem ? full_room : 0,
						       .shared_reg = shared_reg };
		if (plan->flags & KEXEC_INTO_AUXOS_PLAN_LATE && initrd.len) {
			/* the jump rewrites these two values in the staged tree */
			int ch = fdt_path_offset(fdt, "/chosen");
			int slen = 0, elen = 0;
			const char *s = ch < 0 ? NULL : fdt_getprop(fdt, ch, "linux,initrd-start", &slen);
			const char *e = ch < 0 ? NULL : fdt_getprop(fdt, ch, "linux,initrd-end", &elen);

			if (!s || !e || slen != 8 || elen != 8) {
				err(a, "no initramfs properties in /chosen to place at the jump");
				goto out;
			}
			segs[n - 1].initrd_start = s - (const char *)fdt;
			segs[n - 1].initrd_end = e - (const char *)fdt;
		}
		for (unsigned int i = 0; i < n; i++)
			if (kia_segment(&segs[i], data[i]) < 0) {
				err(a, "segment: %s", strerror(errno));
				goto out;
			}
		if (kia_arm(image_addr, dtb_addr) < 0) {
			err(a, "arm: %s", strerror(errno));
			goto out;
		}
	}
#undef TREE_RANGE
	info(a, "armed: run `svc power reboot kexec-into-auxos` to enter AuxOS");
	armed = false;
	ret = AKL_OK;
out:
	if (armed && fd >= 0)
		kia_disarm();
	kia_close();
	free(plan);
	free(fdt);
	free(cmdline);
	free(image.data);
	free(initrd.data);
	free(tree.data);
	free(a);
	return ret;
}
