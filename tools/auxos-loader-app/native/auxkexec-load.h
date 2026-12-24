/* SPDX-License-Identifier: GPL-2.0 */
/*
 * libauxkexec-load: stage AuxOS for the kexec-into-auxos module from a rooted
 * Android.
 *
 * The loader's logic as a library, so the command line (auxkexec-load) and
 * the app's JNI wrapper (libauxkexec-load.jni.so) run the same code. Every
 * message goes through the caller's log callback; nothing is printed.
 */
#ifndef AUXKEXEC_LOAD_H
#define AUXKEXEC_LOAD_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AKL_EXPORT __attribute__((visibility("default")))

/* Results: the command line's exit codes. */
enum {
	AKL_OK = 0,
	AKL_FAIL = 1,	/* the plan, the files or the module said no */
	AKL_USAGE = 2,	/* options that do not go together */
};

enum akl_level {
	AKL_INFO = 0,	/* progress and the plan */
	AKL_ERROR = 1,	/* why it stopped, or a warning */
};

/* One message, without a trailing newline. */
typedef void (*akl_log_fn)(void *ctx, enum akl_level level, const char *msg);

#define AKL_MAX_KEYS 16
/* the largest /etc/adb/adb_keys AuxOS's adbd reads */
#define AKL_ADB_KEYS_MAX 32768

struct akl_options {
	const char *cmdline;		/* the AuxOS command line (required) */
	const char *image;		/* the arm64 Image (required) */
	const char *initramfs;		/* NULL: boot without one */
	const char *out_tree;		/* write the edited tree here; NULL: don't */
	const char *device;		/* the module's device */
	/* inputs read from the running system; "none" skips a check */
	const char *cma_dir;		/* <dir>/<node>/{base_pfn,count} */
	const char *bufinfo;		/* dma-buf bufinfo, for live secure heaps */
	const char *iomem;		/* /proc/iomem as root */
	const char *proc_cmdline;	/* the bootloader's parameters ... */
	const char *proc_bootconfig;	/* ... or its bootconfig */
	/*
	 * Android's adb_keys, handed to AuxOS as /etc/adb/adb_keys in a cpio
	 * after the initramfs, so its adbd lets in the hosts Android does.
	 * A missing file adds nothing.
	 */
	const char *adb_keys;
	const char *image_sha256;
	const char *initramfs_sha256;
	uint32_t file_owner;
	/* KEY=value parameters copied from the bootloader's command line */
	const char *keys[AKL_MAX_KEYS];
	int key_count;
	uint64_t image_addr;		/* fixed Image address, unless auto_place */
	uint64_t initramfs_limit;	/* the initramfs ends below this */
	bool auto_place;		/* the module places all destinations */
	uint64_t ram_mb;		/* claim this much RAM (needs auto_place) */
	bool full_mem;			/* every 2 MiB block Android owns (auto_place) */
	bool require_readonly;		/* App policy: require qcom_ufs.readonly=1 */
	bool dry_run;			/* plan and check; do not touch the module */
	bool skip_checks;		/* test only: leave the range checks to the module */
};

/* The defaults auxkexec-load has always used. */
extern AKL_EXPORT void akl_options_init(struct akl_options *o);

/*
 * Edit the tree, plan, check, then (unless dry_run) declare, stream and arm.
 * Armed, the jump is a framework reboot: `svc power reboot kexec-into-auxos`.
 */
extern AKL_EXPORT int akl_load(const struct akl_options *o, akl_log_fn log, void *ctx);
extern AKL_EXPORT int akl_validate_cmdline(const char *cmdline);
extern AKL_EXPORT int akl_validate_app_cmdline(const char *cmdline);
extern AKL_EXPORT int akl_validate_loader_cmdline(const char *cmdline, bool require_readonly);
extern AKL_EXPORT int akl_verify_file_digest(const char *path, const char *sha256, uint32_t owner);

/* Drop whatever the module holds. */
extern AKL_EXPORT int akl_disarm(const char *device, akl_log_fn log, void *ctx);

/*
 * Load a kernel module with each undefined symbol bound to its
 * /proc/kallsyms address (as KernelSU's ksud insmod does), so the kernel
 * neither resolves it nor checks its CRC. kallsyms is the path to read
 * (NULL: /proc/kallsyms); the caller's existing CAP_SYSLOG is used. Only a
 * kptr_restrict of 2 is changed, to 1 while /proc/kallsyms is read; when it
 * cannot be put back, the module is not loaded.
 */
extern AKL_EXPORT int akl_insmod(const char *module, const char *params, const char *kallsyms,
				 uint32_t owner, const char *expected_sha256,
				 akl_log_fn log, void *ctx);

extern AKL_EXPORT const char *akl_version(void);

#ifdef __cplusplus
}
#endif
#endif
