// SPDX-License-Identifier: GPL-2.0
/*
 * auxkexec-load: the command line over libauxkexec-load.
 *
 *	auxkexec-load [options] IMAGE [INITRAMFS]
 *	  -c CMDLINE    the AuxOS command line (required)
 *	  -t TREE       the tree to edit (default: the live tree)
 *	  -l TREE       the running kernel's tree (default /sys/firmware/fdt); a
 *	                TREE other than it gets the live tree's memory nodes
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
 *	  -P FILE       read the bootloader's parameters from FILE instead of
 *	                /proc/cmdline ("none" to skip)
 *	  -G FILE       ... and FILE instead of /proc/bootconfig ("none" to skip)
 *	  -k FILE       hand FILE to AuxOS as /etc/adb/adb_keys (default
 *	                /data/misc/adb/adb_keys, Android's; "none" to skip)
 *	  -D DEV        ignored: the module is reached over netlink, not a device
 *	  -r MB         claim MB of free RAM for AuxOS (needs -a auto)
 *	  -R            give AuxOS every 2 MiB block Android owns (needs -a auto)
 *	  -n            plan and check only; do not touch the module
 *	  -f            test only: skip the loader's own destination checks, so
 *	                the module's are what stops a bad plan
 *	  -d            disarm the module and exit
 *
 *	auxkexec-load insmod MODULE [PARAMS]
 *	                load MODULE with its undefined symbols bound to
 *	                /proc/kallsyms (as ksud insmod does)
 *	auxkexec-load version
 *
 * Without INITRAMFS, AuxOS boots with no initramfs. The jump itself is a
 * framework reboot: `svc power reboot kexec-into-auxos`.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "auxkexec-load.h"

static void print(void *ctx, enum akl_level level, const char *msg)
{
	(void)ctx;
	fprintf(level == AKL_ERROR ? stderr : stdout, "%s\n", msg);
	fflush(level == AKL_ERROR ? stderr : stdout);
}

static int usage(const char *argv0)
{
	fprintf(stderr,
		"usage: %s -c CMDLINE [-t TREE] [-a ADDR|auto] [-r RAM_MB|-R] [-e LIMIT] [-o OUT] [-n] IMAGE [INITRAMFS]\n"
		"       %s -d\n"
		"       %s insmod MODULE [PARAMS]\n"
		"       %s version\n", argv0, argv0, argv0, argv0);
	return AKL_USAGE;
}

int main(int argc, char **argv)
{
	struct akl_options o;
	bool disarm = false;
	int opt;

	if (argc >= 2 && !strcmp(argv[1], "insmod")) {
		if (argc < 3 || argc > 4)
			return usage(argv[0]);
		return akl_insmod(argv[2], argc > 3 ? argv[3] : "", NULL, print, NULL);
	}
	if (argc == 2 && !strcmp(argv[1], "version")) {
		puts(akl_version());
		return AKL_OK;
	}
	akl_options_init(&o);
	while ((opt = getopt(argc, argv, "c:t:l:a:e:o:m:b:i:p:P:G:k:D:r:Rnfd")) != -1) {
		switch (opt) {
		case 'c': o.cmdline = optarg; break;
		case 't': o.tree = optarg; break;
		case 'l': o.live_tree = optarg; break;
		case 'a':
			if (!strcmp(optarg, "auto"))
				o.auto_place = true;
			else
				o.image_addr = strtoull(optarg, NULL, 0);
			break;
		case 'e': o.initramfs_limit = strtoull(optarg, NULL, 0); break;
		case 'o': o.out_tree = optarg; break;
		case 'm': o.cma_dir = optarg; break;
		case 'b': o.bufinfo = optarg; break;
		case 'i': o.iomem = optarg; break;
		case 'p':
			/* given keys add to the defaults, as before */
			if (o.key_count < AKL_MAX_KEYS)
				o.keys[o.key_count++] = optarg;
			break;
		case 'P': o.proc_cmdline = optarg; break;
		case 'G': o.proc_bootconfig = optarg; break;
		case 'k': o.adb_keys = optarg; break;
		case 'D': o.device = optarg; break;
		case 'r': o.ram_mb = strtoull(optarg, NULL, 0); break;
		case 'R': o.full_mem = true; break;
		case 'n': o.dry_run = true; break;
		case 'f': o.skip_checks = true; break;
		case 'd': disarm = true; break;
		default: return AKL_USAGE;
		}
	}
	if (disarm)
		return akl_disarm(o.device, print, NULL);
	if (argc - optind < 1 || argc - optind > 2 || !o.cmdline)
		return usage(argv[0]);
	o.image = argv[optind];
	o.initramfs = argc - optind == 2 ? argv[optind + 1] : NULL;
	return akl_load(&o, print, NULL);
}
