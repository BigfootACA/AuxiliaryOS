// SPDX-License-Identifier: GPL-2.0
/*
 * kexec-into-auxos-load: stage AuxOS for the kexec-into-auxos module, from a
 * rooted Android.
 *
 *	kexec-into-auxos-load [options] IMAGE INITRAMFS
 *	  -c CMDLINE    the AuxOS command line (required); the tree is always the
 *	                running kernel's, /sys/firmware/fdt
 *	  -a ADDR       the Image's physical address (default 0xa8200000); "auto"
 *	                lets the module place the Image, initramfs and tree in
 *	                free memory it claims when arming
 *	  -e ADDR       the initramfs ends below this (default 0xb8000000)
 *	  -o FILE       write the edited tree to FILE
 *	  -m DIR        pin dynamic reserved-memory nodes where Android placed them:
 *	                asked of the module when it is loaded, else read
 *	                from DIR/<node>/{base_pfn,count} (default
 *	                /sys/kernel/debug/cma when it exists; "none" to skip)
 *	  -b FILE       refuse while FILE lists a secure-heap dma-buf (default
 *	                /sys/kernel/debug/dma_buf/bufinfo when it exists)
 *	  -i FILE       reserve every part of the tree's memory that FILE (Android's
 *	                /proc/iomem, read as root) does not list as System RAM and
 *	                no reserved-memory node covers: dynamic no-map placements
 *	                (default /proc/iomem; "none" to skip)
 *	  -p KEY        append KEY=value as the bootloader gave it to Android (from
 *	                /proc/cmdline, else /proc/bootconfig); repeatable. Default:
 *	                androidboot.serialno, androidboot.slot_suffix,
 *	                msm_drm.dsi_display0 and mem, which AuxOS reads from the
 *	                bootloader's command line
 *	  -k DIR        the RTC AuxOS's clock is calibrated against: its counter
 *	                (DIR/since_epoch) and CLOCK_REALTIME, read together, go on
 *	                its node (DIR/device/of_node) as auxos,rtc-reference
 *	                (default /sys/class/rtc/rtc0; "none" to skip)
 *	  -C SECONDS    test only: CLOCK_REALTIME reads SECONDS
 *	  -n            plan and check only; do not touch the module
 *	  -f            test only: skip the loader's own destination checks, so
 *	                the module's are what stops a bad plan
 *	  -d            disarm the module and exit
 *	  -s            print whether the module is idle, holds a plan or is armed
 *
 * It edits the tree's /chosen (bootargs, initrd range; this boot's seeds,
 * EFI and crash-kernel pointers dropped), places the three payloads the way
 * the bootloader does, checks every destination against the tree's memory
 * and reserved regions, then declares, streams and arms. A dynamic
 * reserved-memory node it cannot place is refused, not guessed. The jump itself is `setprop sys.powerctl reboot,kexec-into-auxos`.
 *
 * The parts of the work are listed in kexec-into-auxos-load.h.
 */
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <libfdt.h>
#include "kexec-into-auxos-load.h"
#include "kexec-into-auxos-policy.h"
#include "kexec-into-auxos-rtc.h"

int main(int argc, char **argv)
{
	const char *cmdline = NULL, *tree_path = live_tree_path(), *out_path = NULL;
	const char *cma_dir = "/sys/kernel/debug/cma", *bufinfo = "/sys/kernel/debug/dma_buf/bufinfo";
	const char *iomem = "/proc/iomem", *rtc_dir = "/sys/class/rtc/rtc0";
	long long rtc_clock = -1;
	const char *keys[16] = { "androidboot.serialno", "androidboot.slot_suffix",
				 "msm_drm.dsi_display0", "mem" };
	int key_count = 4;
	static char full_cmdline[4096];
	uint64_t image_addr = 0xa8200000ULL, initrd_limit = 0xb8000000ULL;
	bool dry_run = false, disarm = false, skip_checks = false, auto_place = false;
	bool show_state = false;
	uint64_t ram_mb = 0;
	bool full_mem = false;
	size_t bitmap_reg = 0, shared_reg = 0;
	struct blob image, initrd, tree;
	uint64_t image_size, initrd_addr, dtb_addr;
	int opt, r, chosen, kfd;
	void *fdt;
	bool planned = false, armed = false;

	while ((opt = getopt(argc, argv, "c:a:e:o:m:b:i:p:k:C:r:Rnfds")) != -1) {
		switch (opt) {
		case 'c': cmdline = optarg; break;
		case 'a':
			if (!strcmp(optarg, "auto"))
				auto_place = true;
			else
				image_addr = strtoull(optarg, NULL, 0);
			break;
		case 'e': initrd_limit = strtoull(optarg, NULL, 0); break;
		case 'o': out_path = optarg; break;
		case 'm': cma_dir = optarg; break;
		case 'b': bufinfo = optarg; break;
		case 'i': iomem = optarg; break;
		case 'p':
			if (key_count < 16)
				keys[key_count++] = optarg;
			break;
		case 'k': rtc_dir = optarg; break;
		case 'C': rtc_clock = strtoll(optarg, NULL, 0); break;
		case 'r': ram_mb = strtoull(optarg, NULL, 0); break;
		case 'R': full_mem = true; break;
		case 'n': dry_run = true; break;
		case 'f': skip_checks = true; break;
		case 'd': disarm = true; break;
		case 's': show_state = true; break;
		default: return 2;
		}
	}
	if (disarm) {
		if (kia_open() < 0 || kia_disarm() < 0) {
			perror("disarm");
			return 1;
		}
		puts("disarmed");
		return 0;
	}
	if (show_state) {
		static const char *const names[] = { "idle", "planned", "armed" };
		uint32_t state;

		if (kia_open() < 0 || kia_state(&state) < 0) {
			perror("state");
			return 1;
		}
		puts(state < 3 ? names[state] : "unknown");
		return 0;
	}
	if (argc - optind != 2 || !cmdline) {
		fprintf(stderr, "usage: %s -c CMDLINE [-a ADDR|auto] [-r RAM_MB|-R] [-e LIMIT] [-o OUT] [-n] IMAGE INITRAMFS\n", argv[0]);
		return 2;
	}
	if (ram_mb && !auto_place) {
		fputs("-r needs -a auto\n", stderr);
		return 2;
	}
	if (full_mem && ram_mb) {
		fputs("-R needs -a auto and no -r\n", stderr);
		return 2;
	}
	if (ram_mb > (UINT64_MAX >> 20)) {
		fputs("-r value overflows 64-bit byte size\n", stderr);
		return 2;
	}
	if (auto_place && !ram_mb && !full_mem) {
		fputs("-a auto needs -r or -R\n", stderr);
		return 2;
	}
	if ((r = read_file(argv[optind], &image, 0)) || (r = read_file(argv[optind + 1], &initrd, 0)) ||
	    (r = read_file(tree_path, &tree, 0))) {
		fprintf(stderr, "read: %s\n", strerror(-r));
		return 1;
	}

	/* the bootloader's parameters AuxOS reads, as Android got them */
	snprintf(full_cmdline, sizeof(full_cmdline), "%s", cmdline);
	for (int i = 0; i < key_count; i++) {
		char param[512];

		if (strstr(cmdline, keys[i]) || !boot_param(keys[i], param, sizeof(param)))
			continue;
		if (strlen(full_cmdline) + strlen(param) + 2 >= sizeof(full_cmdline)) {
			fputs("the command line is too long\n", stderr);
			return 1;
		}
		strcat(full_cmdline, " ");
		strcat(full_cmdline, param);
	}
	cmdline = full_cmdline;
	if (kexec_auxos_bad_cmdline(cmdline) || !kexec_auxos_has_readonly_token(cmdline)) {
		fputs("command line needs one qcom_ufs.readonly=1 token; debug/verbose and invalid loglevel are forbidden\n",
		      stderr);
		return 2;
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
			fprintf(stderr, "%s: %s\n", argv[optind], why);
			return 1;
		}
	}

	/* the tree: /chosen gets this boot's command line and initramfs */
	fdt = calloc(1, tree.len + TREE_ROOM);
	if (!fdt || tree.len < sizeof(struct fdt_header) || fdt_check_header(tree.data) ||
	    fdt_totalsize(tree.data) > tree.len || fdt_check_full(tree.data, tree.len) ||
	    fdt_open_into(tree.data, fdt, tree.len + TREE_ROOM)) {
		fputs("the tree is not a valid FDT\n", stderr);
		return 1;
	}
	if (strcmp(bufinfo, "none")) {
		int buffers = secure_buffers(bufinfo);

		if (buffers < 0) {
			fputs("cannot read secure-heap buffer info\n", stderr);
			return 1;
		}
		if (buffers) {
			fprintf(stderr, "%d secure-heap buffers are live: their memory is lent away; not arming\n",
				buffers);
			return 1;
		}
	}
	kfd = kia_open();
	if (pin_dynamic_regions(fdt, kfd, cma_dir) < 0) {
		fputs("cannot pin the dynamic reserved-memory nodes\n", stderr);
		kia_close();
		return 1;
	}
	kia_close();
	if (unplaced_dynamic_regions(fdt)) {
		fputs("not arming: AuxOS would place those nodes anew over memory Android may have lent away\n",
		      stderr);
		return 1;
	}
	if (collect_regions(fdt) < 0) {
		fputs("FDT memory or reserved-memory range overflows\n", stderr);
		return 1;
	}
	full_room = bitmap_room(iomem);
	if (strcmp(iomem, "none") && reserve_gaps(fdt, iomem) < 0) {
		fputs("cannot reserve the gaps Android left\n", stderr);
		return 1;
	}
	if (auto_place) {
		/* placeholders of the final size, filled in once the module places */
		image_addr = initrd_addr = dtb_addr = 0;
	} else {
		if (initrd.len > initrd_limit) {
			fputs("initramfs does not fit below limit\n", stderr);
			return 1;
		}
		initrd_addr = ALIGN_DOWN(initrd_limit - initrd.len, SZ_4K);
	}
	chosen = fdt_path_offset(fdt, "/chosen");
	if (chosen < 0)
		chosen = fdt_add_subnode(fdt, 0, "chosen");
	if (chosen < 0 ||
	    initrd.len > UINT64_MAX - initrd_addr ||
	    fdt_setprop_string(fdt, chosen, "bootargs", cmdline) ||
	    set_u64(fdt, chosen, "linux,initrd-start", initrd_addr) ||
	    set_u64(fdt, chosen, "linux,initrd-end", initrd_addr + initrd.len)) {
		fputs("cannot edit /chosen\n", stderr);
		return 1;
	}
	sanitize_chosen(fdt, chosen);
	rtc_reference(fdt, rtc_dir, rtc_clock);
	fdt_pack(fdt);
	/*
	 * The tree goes in the 2 MB block below the initramfs's own: destination
	 * pages the module has to take from the allocator are claimed one
	 * pageblock-aligned run at a time, and a second claim cannot share a
	 * pageblock with a first.
	 */
	if (fdt_totalsize(fdt) > SZ_2M) {
		fputs("the tree is larger than 2 MB\n", stderr);
		return 1;
	}
	if (!auto_place) {
		uint64_t initrd_block = ALIGN_DOWN(initrd_addr, SZ_2M);

		if (initrd_block < SZ_2M) {
			fputs("no 2 MB block below initramfs for tree\n", stderr);
			return 1;
		}
		dtb_addr = initrd_block - SZ_2M;
	}
	printf("bootargs  %s\n", cmdline);
	printf("regions   %d memory, %d reserved\n", memory_count, reserved_count);
	if (auto_place && dry_run) {
		printf("Image     %#" PRIx64 " bytes, file %zu bytes\n", image_size, image.len);
		printf("initramfs %#zx bytes\n", initrd.len);
		printf("tree      %#x bytes\n", fdt_totalsize(fdt));
		puts("placement: by the module when arming");
	} else if (!auto_place && check_plan(image_addr, image_size, initrd_addr, initrd.len,
					     dtb_addr, fdt_totalsize(fdt), skip_checks)) {
		return 1;
	}
	/*
	 * A dry run at a fixed placement writes the full-memory tree the jump
	 * would fill in, so it can be checked; with -a auto the module places
	 * the destinations and only the sizes are known here.
	 */
	if (dry_run && full_mem && !auto_place) {
		if (full_memory(fdt, tree.len + TREE_ROOM, &bitmap_reg, &shared_reg)) {
			fputs("cannot make room for the full memory map\n", stderr);
			return 1;
		}
		printf("memory    kept; unusable-memory bitmap %llu bytes at tree offset %#zx, filled in at the jump\n",
		       (unsigned long long)full_room, bitmap_reg);
	}
	if (out_path && write_tree(out_path, fdt))
		return 1;
	if (dry_run) {
		puts("plan OK (dry run)");
		return 0;
	}

	if (kia_open() < 0) {
		perror("the kexec-into-auxos module");
		return 1;
	}
	static struct kexec_into_auxos_plan plan;	/* large: not on the stack */

	uint64_t fdt_size = fdt_totalsize(fdt);

	if (image_size > UINT64_MAX - (SZ_4K - 1) ||
	    initrd.len > UINT64_MAX - (SZ_4K - 1) ||
	    fdt_size > UINT64_MAX - (SZ_4K - 1)) {
		fputs("payload length overflows page alignment\n", stderr);
		return 1;
	}
	plan.count = 3;
	plan.range[0].dest = auto_place ? KEXEC_INTO_AUXOS_DEST_AUTO : image_addr;
	plan.range[0].len = ALIGN_UP(image_size, SZ_4K);
	plan.range[1].dest = auto_place ? KEXEC_INTO_AUXOS_DEST_AUTO : initrd_addr;
	plan.range[1].len = ALIGN_UP(initrd.len, SZ_4K);
	plan.range[2].dest = auto_place ? KEXEC_INTO_AUXOS_DEST_AUTO : dtb_addr;
	plan.range[2].len = ALIGN_UP(fdt_size, SZ_4K);
	if (ram_mb) {
		/* room for the rewritten /memory */
		if (ram_mb > (UINT64_MAX >> 20) ||
		    plan.range[2].len > UINT64_MAX - RAM_TREE_SLACK) {
			fputs("RAM plan size overflows\n", stderr);
			return 1;
		}
		plan.range[2].len += RAM_TREE_SLACK;
		plan.ram_want = ram_mb << 20;
	}
	if (full_mem) {
		if (!auto_place) {
			fputs("-R needs -a auto and no -r\n", stderr);
			return 2;
		}
		if (plan.range[2].len > UINT64_MAX - FULL_TREE_SLACK) {
			fputs("tree plan size overflows\n", stderr);
			return 1;
		}
		/* room for the unusable-memory bitmap */
		plan.range[2].len += FULL_TREE_SLACK;
		plan.flags |= KEXEC_INTO_AUXOS_PLAN_FULL_MEM;
	}
	if (auto_place) {
		/* the module places each range clear of the new tree's reservations */
		if (reserved_count > KEXEC_INTO_AUXOS_MAX_AVOID) {
			fprintf(stderr, "%d reservations; the module takes %d to avoid\n",
				reserved_count, KEXEC_INTO_AUXOS_MAX_AVOID);
			return 1;
		}
		plan.avoid_count = reserved_count;
		for (int i = 0; i < reserved_count; i++) {
			plan.avoid[i].start = reserved[i].start;
			plan.avoid[i].end = reserved[i].end;
		}
	}
	if (kia_plan(&plan) < 0) {
		perror("plan");
		return 1;
	}
	planned = true;
	if (auto_place) {
		const char *why;

		image_addr = plan.range[0].dest;
		initrd_addr = plan.range[1].dest;
		dtb_addr = plan.range[2].dest;
		why = check_image(&image, image_addr, &image_size);
		if (why) {
			fprintf(stderr, "the placed Image at %#" PRIx64 ": %s\n", image_addr, why);
			goto disarm_out;
		}
		chosen = fdt_path_offset(fdt, "/chosen");
		if (chosen < 0 ||
		    initrd.len > UINT64_MAX - initrd_addr ||
		    fdt_setprop_inplace_u64(fdt, chosen, "linux,initrd-start", initrd_addr) ||
		    fdt_setprop_inplace_u64(fdt, chosen, "linux,initrd-end", initrd_addr + initrd.len)) {
			fputs("cannot place the initramfs in /chosen\n", stderr);
			goto disarm_out;
		}
		if (ram_mb && (restrict_memory(fdt, tree.len + TREE_ROOM, &plan) ||
			       ALIGN_UP(fdt_totalsize(fdt), SZ_4K) > plan.range[2].len)) {
			fputs("cannot rewrite /memory to the claimed RAM\n", stderr);
			goto disarm_out;
		}
		if (full_mem && (full_memory(fdt, tree.len + TREE_ROOM, &bitmap_reg, &shared_reg) ||
				 ALIGN_UP(fdt_totalsize(fdt), SZ_4K) > plan.range[2].len)) {
			fputs("cannot make room for the full memory map\n", stderr);
			goto disarm_out;
		}
		if (full_mem)
			printf("memory    kept; unusable-memory bitmap %llu bytes at tree offset %#zx, filled in at the jump\n",
			       (unsigned long long)full_room, bitmap_reg);
		if (check_plan(image_addr, image_size, initrd_addr, initrd.len,
			       dtb_addr, fdt_totalsize(fdt), skip_checks) ||
		    (out_path && write_tree(out_path, fdt))) {
			goto disarm_out;
		}
	}
	struct kexec_into_auxos_segment segs[3] = {
		{ image.len, image_addr },
		{ initrd.len, initrd_addr },
		{ fdt_totalsize(fdt), dtb_addr,
		  .bitmap_reg = bitmap_reg, .bitmap_len = full_mem ? full_room : 0,
		  .shared_reg = shared_reg },
	};
	const void *data[3] = { image.data, initrd.data, fdt };

	for (int i = 0; i < 3; i++)
		if (kia_segment(&segs[i], data[i]) < 0) {
			perror("segment");
			goto disarm_out;
		}
	if (kia_arm(image_addr, dtb_addr) < 0) {
		perror("arm");
		goto disarm_out;
	}
	armed = true;
	puts("armed: run `setprop sys.powerctl reboot,kexec-into-auxos` to enter AuxOS");
	kia_close();
	return 0;

disarm_out:
	if (planned && !armed)
		kia_disarm();
	kia_close();
	return 1;
}
