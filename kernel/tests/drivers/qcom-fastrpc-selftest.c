// SPDX-License-Identifier: GPL-2.0-only
#define TAG "qcom-fastrpc-test"
#include <defines.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/fs/devtmpfs.h>
#include <kernel/fs/device-groups.h>
#include <kernel/soc/qcom/fastrpc.h>
#include <kernel/task/perm.h>
#include <kernel/task/fd.h>
#include <kernel/task/task.h>
#include <kernel/tests/selftest.h>

extern int fastrpc_test_context_lifetime(void);
extern int fastrpc_test_user_ref_lifetime(void);
extern int fastrpc_test_remove_drain(void);
extern int fastrpc_test_register_node(const char *name, dev_t devt, bool secure);

static bool fastrpc_node_permissions(void)
{
	const char *name = "fastrpc-permission-selftest";
	dev_t devt = makedev(246, 255);
	perm_cred unprivileged = {.uid = 1000, .gid = 1000};
	perm_cred member = {.uid = 1000, .gid = 1000, .ngroups = 1,
			    .groups = {DEVICE_GID_FASTRPC}};
	file *node = NULL;
	file_perm perm;
	bool valid;

	security_subject_capture(NULL,&unprivileged.security);
	member.security=unprivileged.security;
	if (fastrpc_test_register_node(name, devt, false))
		return false;
	valid = file_open(NULL, &node, "/dev/fastrpc-permission-selftest", FILE_PATH) == 0;
	if (valid) {
		valid = file_get_perm(node, &perm) == 0;
		if (valid) {
			valid = !perm.uid && perm.gid == DEVICE_GID_FASTRPC &&
				(perm.mode & 0777) == 0660;
			file_perm_fini(&perm);
		}
		valid = valid &&
			file_permission_cred(node, &unprivileged, PERM_READ) == EACCES &&
			file_permission_cred(node, &unprivileged, PERM_WRITE) == EACCES &&
			file_permission_cred(node, &member, PERM_READ) == 0 &&
			file_permission_cred(node, &member, PERM_WRITE) == 0;
		file_unref(node);
	}
	return devfs_unregister(name, FILE_CHAR, devt) == 0 && valid;
}
extern int fastrpc_test_fixed_pool_allocation(void);
extern int fastrpc_test_pool_release_failure(void);
extern int fastrpc_test_orphan_release_race(void);
extern int fastrpc_test_open_release_race(void);
extern int fastrpc_test_timeout_retention(void);
extern int fastrpc_test_dma_table_ownership(void);
extern int fastrpc_test_dma_table_exec(void);
extern int fastrpc_test_remove_devfs_busy(void);
extern int fastrpc_test_remove_reaps_all(void);
extern int fastrpc_test_late_response_lookup(void);
extern int fastrpc_test_late_response_callback(void);
extern int fastrpc_test_dma_table_reclaim(void);
extern int fastrpc_test_devfs_terminal_error(void);

struct fastrpc_fixture {
	uint32_t storage[1024];
	fdt tree;
	of_node fastrpc;
	of_node glink;
	of_node vendor_edge;
	of_node remote;
	of_node vendor;
};

static int fastrpc_test_tree(struct fastrpc_fixture *fixture, bool restricted)
{
	fdt32_t spec[3] = {
	    cpu_to_fdt32(1), cpu_to_fdt32(0x800), cpu_to_fdt32(2)};
	fdt32_t vmids[4] = {
	    cpu_to_fdt32(3), cpu_to_fdt32(15), cpu_to_fdt32(5),
	    cpu_to_fdt32(6)};
	fdt32_t alloc_ranges[4] = {
	    cpu_to_fdt32(0), cpu_to_fdt32(0), cpu_to_fdt32(0),
	    cpu_to_fdt32(0x80000000)};
	fdt32_t region_size[2] = {cpu_to_fdt32(0), cpu_to_fdt32(0x1000000)};
	fdt32_t alignment[2] = {cpu_to_fdt32(0), cpu_to_fdt32(0x400000)};
	fdt32_t fixed_reg[4] = {
	    cpu_to_fdt32(0), cpu_to_fdt32(0x90000000), cpu_to_fdt32(0),
	    cpu_to_fdt32(0x200000)};
	fdt32_t fastrpc_mem = cpu_to_fdt32(3);
	int root, remote, glink, edge, node, vendor, cb, reserved;

	fixture->tree = fixture->storage;
	if (fdt_create_empty_tree(fixture->tree, sizeof(fixture->storage)))
		return EINVAL;
	root = fdt_add_subnode(fixture->tree, 0, "iommu");
	if (root < 0 || fdt_setprop_u32(fixture->tree, root, "phandle", 1) ||
	    fdt_setprop_u32(fixture->tree, root, "#iommu-cells", 2))
		return EINVAL;
	reserved = fdt_add_subnode(fixture->tree, 0, "reserved-memory");
	if (reserved < 0 ||
	    fdt_setprop_u32(fixture->tree, reserved, "#address-cells", 2) ||
	    fdt_setprop_u32(fixture->tree, reserved, "#size-cells", 2))
		return EINVAL;
	root = fdt_add_subnode(fixture->tree, reserved, "fastrpc");
	if (root < 0 || fdt_setprop_u32(fixture->tree, root, "phandle", 3) ||
	    fdt_setprop_string(fixture->tree, root, "compatible",
			       "shared-dma-pool") ||
	    fdt_setprop(fixture->tree, root, "alloc-ranges", alloc_ranges,
			sizeof(alloc_ranges)) ||
	    fdt_setprop(fixture->tree, root, "size", region_size,
			sizeof(region_size)) ||
	    fdt_setprop(fixture->tree, root, "alignment", alignment,
			sizeof(alignment)) ||
	    fdt_setprop_empty(fixture->tree, root, "reusable"))
		return EINVAL;
	root = fdt_add_subnode(fixture->tree, reserved, "fastrpc-fixed");
	if (root < 0 || fdt_setprop_u32(fixture->tree, root, "phandle", 4) ||
	    fdt_setprop_string(fixture->tree, root, "compatible",
			       "shared-dma-pool") ||
	    fdt_setprop(fixture->tree, root, "reg", fixed_reg,
			sizeof(fixed_reg)))
		return EINVAL;
	remote = fdt_add_subnode(fixture->tree, 0, "remoteproc");
	if (remote < 0 ||
	    fdt_setprop_string(
		fixture->tree, remote, "compatible", "qcom,sdm845-slpi-pas"))
		return EINVAL;
	glink = fdt_add_subnode(fixture->tree, remote, "glink-edge");
	if (glink < 0 ||
	    fdt_setprop_string(fixture->tree, glink, "label", "dsps"))
		return EINVAL;
	edge = fdt_add_subnode(fixture->tree, remote, "glink-edge-vendor");
	if (edge < 0 ||
	    fdt_setprop_string(fixture->tree, edge, "label", "dsps"))
		return EINVAL;
	glink = of_path_offset(fixture->tree, "/remoteproc/glink-edge");
	if (glink < 0)
		return EINVAL;
	node = fdt_add_subnode(fixture->tree, glink, "fastrpc");
	if (node < 0 ||
	    fdt_setprop_string(
		fixture->tree, node, "compatible", "qcom,fastrpc") ||
	    fdt_setprop_string(fixture->tree, node, "label", "sdsp") ||
	    fdt_setprop_string(fixture->tree, node, "qcom,glink-channels",
			       "fastrpcglink-apps-dsp") ||
	    fdt_setprop_string(fixture->tree, node, "qcom,smd-channels",
			       "fastrpcsmd-apps-dsp") ||
	    fdt_setprop(fixture->tree, node, "qcom,vmids", vmids,
			sizeof(vmids)) ||
	    fdt_setprop(fixture->tree, node, "memory-region", &fastrpc_mem,
			sizeof(fastrpc_mem)) ||
	    fdt_setprop(fixture->tree, node, "qcom,non-secure-domain", NULL, 0))
		return EINVAL;
	cb = fdt_add_subnode(fixture->tree, node, "compute-cb@0");

	if (cb < 0 ||
	    fdt_setprop_string(
		fixture->tree, cb, "compatible", "qcom,fastrpc-compute-cb") ||
	    fdt_setprop(fixture->tree, cb, "iommus", spec, sizeof(spec)))
		return EINVAL;
	vendor = fdt_add_subnode(fixture->tree, 0, "qcom,msm_fastrpc");
	if (vendor < 0 ||
	    fdt_setprop_string(fixture->tree, vendor, "compatible",
			       "qcom,msm-fastrpc-compute"))
		return EINVAL;
	cb = fdt_add_subnode(fixture->tree, vendor,
			     "qcom,msm_fastrpc_compute_cb1");
	if (cb < 0 ||
	    fdt_setprop_string(fixture->tree, cb, "compatible",
			       "qcom,msm-fastrpc-compute-cb") ||
	    fdt_setprop_string(fixture->tree, cb, "label", "cdsprpc-smd") ||
	    fdt_setprop(fixture->tree, cb, "iommus", spec, sizeof(spec)))
		return EINVAL;
	cb = fdt_add_subnode(fixture->tree, vendor,
			     "qcom,msm_fastrpc_compute_cb2");
	if (cb < 0 ||
	    fdt_setprop_string(fixture->tree, cb, "compatible",
			       "qcom,msm-fastrpc-compute-cb") ||
	    fdt_setprop_string(fixture->tree, cb, "label", "sdsprpc-smd") ||
	    fdt_setprop(fixture->tree, cb, "iommus", spec, sizeof(spec)))
		return EINVAL;
	node = fdt_add_subnode(fixture->tree, 0,
			       "qcom,msm-adsprpc-mem-region");
	if (node < 0 ||
	    fdt_setprop_string(fixture->tree, node, "compatible",
			       "qcom,msm-adsprpc-mem-region") ||
	    fdt_setprop(fixture->tree, node, "memory-region", &fastrpc_mem,
			sizeof(fastrpc_mem)) ||
	    (restricted &&
	     fdt_setprop_empty(fixture->tree, node, "restrict-access")))
		return EINVAL;
	node = of_path_offset(fixture->tree,
			       "/remoteproc/glink-edge/fastrpc");
	glink = of_path_offset(fixture->tree, "/remoteproc/glink-edge");
	edge = of_path_offset(fixture->tree,
			       "/remoteproc/glink-edge-vendor");
	remote = of_path_offset(fixture->tree, "/remoteproc");
	vendor = of_path_offset(fixture->tree, "/qcom,msm_fastrpc");
	if (node < 0 || glink < 0 || edge < 0 || remote < 0 || vendor < 0)
		return EINVAL;
	fixture->fastrpc = (of_node){.fdt = &fixture->tree, .node = node};
	fixture->glink = (of_node){.fdt = &fixture->tree, .node = glink};
	fixture->vendor_edge = (of_node){
	    .fdt = &fixture->tree, .node = edge};
	fixture->remote = (of_node){.fdt = &fixture->tree, .node = remote};
	fixture->vendor = (of_node){.fdt = &fixture->tree, .node = vendor};
	return 0;
}

static void fastrpc_fd_ownership_test(unsigned int *passed,
				      unsigned int *failed)
{
	fd_table *original = task_current() ? task_current()->files : NULL;
	file *owner = file_new();
	file *foreign = file_new();
	file *alias = file_new();
	file *current;
	int owner_fd = -1, alias_fd = -1;

	if (task_current() && !task_current()->files) {
		task_current()->files = fdtable_new();
		if (!task_current()->files) {
			(*failed)++;
			goto out;
		}
	}

#define fdcheck(_condition, _message)                                          \
	do {                                                                   \
		if (_condition)                                                \
			(*passed)++;                                           \
		else {                                                         \
			(*failed)++;                                           \
			log_error("FAIL: %s", _message);                       \
		}                                                              \
	} while (0)
	fdcheck(owner && foreign && alias,
		"allocate file identities for descriptor ownership tests");
	if (!owner || !foreign || !alias)
		goto out;
	owner_fd = fd_install(owner, 0, FD_CLOEXEC);
	fdcheck(owner_fd >= 0, "install an owned descriptor");
	if (owner_fd < 0)
		goto out;
	fdcheck(fd_close_exact(owner_fd, foreign) == ESTALE,
		"refuse to close a descriptor naming another file");
	current = fd_get(owner_fd);
	fdcheck(current == owner, "leave the mismatched descriptor installed");
	file_unref(current);
	file_ref(owner);
	fdcheck(fd_close_exact(owner_fd, owner) == 0,
		"close the descriptor while its exact file still matches");
	alias_fd = fd_install_at(owner_fd, foreign, FD_CLOEXEC);
	fdcheck(alias_fd == owner_fd &&
			fd_close_exact(owner_fd, owner) == ESTALE,
		"refuse a stale close after the descriptor number is reused");
	current = fd_get(owner_fd);
	fdcheck(current == foreign, "leave the reused descriptor untouched");
	file_unref(current);
	file_unref(owner);
	owner = NULL;
	fdcheck(fd_close(owner_fd) == 0, "close the reused descriptor");
	foreign = NULL;
	alias_fd = fd_install(alias, 0, FD_CLOEXEC);
	fdcheck(alias_fd >= 0, "install an alias descriptor");
	if (alias_fd >= 0) {
		int other_fd = fd_install(file_ref(alias), 0, FD_CLOEXEC);

		fdcheck(other_fd >= 0 && fd_close_exact(alias_fd, alias) == 0,
			"close one descriptor of an aliased file");
		current = fd_get(other_fd);
		fdcheck(current == alias,
			"keep the other alias open after an exact close");
		file_unref(current);
		if (fd_close(other_fd) == 0) {
			alias = NULL;
			fdcheck(true, "close the remaining alias");
		} else {
			fdcheck(false, "close the remaining alias");
		}
	}
out:
	if (owner)
		file_unref(owner);
	if (foreign)
		file_unref(foreign);
	if (alias)
		file_unref(alias);
	if (task_current() && task_current()->files != original) {
		fdtable_unref(task_current()->files);
		task_current()->files = original;
	}
#undef fdcheck
}

static int qcom_fastrpc_selftest(void)
{
	struct fastrpc_fixture *fixture = zalloc(sizeof(*fixture));
	uint8_t *payload = zalloc(2048);
	fastrpc_direct_config direct;
	fastrpc_domain_desc domain;
	of_node iommu_node;
	uint64_t pages[] = {
	    UINT64_C(0x81000000), UINT64_C(0x82000000)};
	fastrpc_protocol_buffer buffers[] = {
	    {.remote_address = UINT64_C(0x10010000),
	     .length = 3},
	    {.remote_address = UINT64_C(0x10011000),
	     .length = 5},
	};
	uint32_t scalars = FASTRPC_SCALARS(5, 1, 1);
	static const char *const advertised[] = {
	    "fastrpcglink-apps-dsp",
	    "fastrpcsmd-apps-dsp",
	    "apr_audio_svc",
	};
	fastrpc_protocol_layout layout;
	fastrpc_wire_response response = {0};
	unsigned int passed = 0, failed = 0;
	int r = 0;
#define check(_condition, _message)                                            \
	do {                                                                   \
		if (_condition)                                                \
			passed++;                                              \
		else {                                                         \
			failed++;                                              \
			log_error("FAIL: %s", _message);                       \
		}                                                              \
	} while (0)
	r = fastrpc_test_tree(fixture, false);
	if (r)
		goto out;
	fastrpc_fd_ownership_test(&passed, &failed);
	check(!fastrpc_test_user_ref_lifetime(),
	      "do not revive a FastRPC user after its final reference is dropped");
	check(!fastrpc_test_context_lifetime(),
	      "keep timed-out context state alive through close and late response");
	check(!fastrpc_test_remove_drain(),
	      "removal claims every context before a concurrent reaper frees it");
	check(!fastrpc_test_remove_reaps_all(),
	      "remove drains every timed-out context before releasing a channel");
	check(!fastrpc_test_late_response_lookup(),
	      "route a late response to the quarantined context after slot reuse");
	check(!fastrpc_test_late_response_callback(),
	      "route a late DSP response after a context slot is reused");
	r = fastrpc_select_domain(&fixture->fastrpc, &domain);
	check(!r &&
		  domain.domain == FASTRPC_DOMAIN_SDSP && !domain.secure &&
		  !strcmp(domain.name, "sdsp"),
	      "select SDSP from an explicit label");
	check(!fastrpc_select_domain(&fixture->glink, &domain) &&
		  domain.domain == FASTRPC_DOMAIN_SDSP &&
		  !strcmp(domain.name, "sdsp"),
	      "map the legacy dsps GLINK edge to SDSP");
	check(!fastrpc_direct_config_parse(&fixture->fastrpc, &direct) &&
			  direct.vmcount == 4 && direct.vmids[0] == 3 &&
			  direct.vmids[1] == 15 && direct.vmids[2] == 5 &&
			  direct.vmids[3] == 6 && direct.has_region &&
			  direct.region_size == 0x1000000 &&
			  direct.alignment == 0x400000 &&
			  direct.alloc_start == 0 &&
			  direct.alloc_end == 0x80000000 &&
			  !direct.region_fixed &&
			  direct.region.node ==
			      of_path_offset(fixture->tree,
					      "/reserved-memory/fastrpc"),
	      "parse FastRPC VMIDs and the direct-mapping pool");
	check(!fastrpc_select_direct_config(&fixture->fastrpc,
					    FASTRPC_DOMAIN_SDSP, &direct) &&
			  direct.vmcount == 4 && direct.has_region &&
			  direct.region.node ==
			      of_path_offset(fixture->tree,
					      "/reserved-memory/fastrpc"),
	      "prefer configuration on an explicit FastRPC node");
	check(fastrpc_vmid_mask(direct.vmids, direct.vmcount) ==
			  (BIT(3) | BIT(15) | BIT(5) | BIT(6)),
	      "build the SCM destination mask from the DT VMIDs");
	check(!fastrpc_select_direct_config(&fixture->vendor_edge,
					    FASTRPC_DOMAIN_SDSP, &direct) &&
			  direct.vmcount == 4 && direct.vmids[0] == 3 &&
			  direct.vmids[1] == 15 && direct.vmids[2] == 5 &&
			  direct.vmids[3] == 6 && direct.has_region &&
			  direct.region_size == 0x1000000 &&
			  direct.alignment == 0x400000 &&
			  direct.region.node ==
			      of_path_offset(fixture->tree,
					      "/reserved-memory/fastrpc"),
	      "assign the vendor FastRPC memory to the DSP VMIDs");
	struct fastrpc_fixture *restricted = zalloc(sizeof(*restricted));

	check(restricted &&
		  !fastrpc_test_tree(restricted, true) &&
		  !fastrpc_select_direct_config(&restricted->vendor_edge,
						FASTRPC_DOMAIN_SDSP, &direct) &&
		  !direct.vmcount && direct.has_region,
	      "keep vendor FastRPC memory HLOS-owned with restrict-access");
	free(restricted);
	check(fastrpc_select_direct_config(NULL, FASTRPC_DOMAIN_SDSP,
					   &direct) == ENOENT &&
		  !direct.vmcount && !direct.has_region,
	      "clear the direct configuration for a missing node");
	check(fastrpc_direct_config_parse(&fixture->glink, &direct) == ENOENT,
	      "leave a vendor GLINK edge without a direct-mapping pool");
	check(fastrpc_direct_config_parse(NULL, &direct) == ENOENT &&
	      !direct.vmcount && !direct.has_region,
	      "treat an OF-less RPMsg channel as having no direct pool");
	int config_node = fixture->fastrpc.node;
	fdt32_t bad_range[4] = {
	    cpu_to_fdt32(0), cpu_to_fdt32(0x1000), cpu_to_fdt32(0),
	    cpu_to_fdt32(0x1000)};
	fdt32_t full_range[4] = {
	    cpu_to_fdt32(0), cpu_to_fdt32(0), cpu_to_fdt32(0),
	    cpu_to_fdt32(0x80000000)};
	fdt32_t fixed_mem = cpu_to_fdt32(4);
	fdt32_t dynamic_mem = cpu_to_fdt32(3);

	int region_node = of_path_offset(fixture->tree,
					  "/reserved-memory/fastrpc");

	if (region_node < 0 ||
	    fdt_setprop(fixture->tree, region_node, "alloc-ranges", bad_range,
			sizeof(bad_range))) {
		r = EINVAL;
		goto out;
	}
	check(fastrpc_direct_config_parse(&fixture->fastrpc, &direct) ==
		  ENOSPC,
	      "reject an aligned range that starts beyond its end");
	if (fdt_setprop(fixture->tree, region_node, "alloc-ranges", full_range,
			sizeof(full_range))) {
		r = EINVAL;
		goto out;
	}
	if (fdt_setprop(fixture->tree, config_node, "memory-region", &fixed_mem,
			sizeof(fixed_mem))) {
		r = EINVAL;
		goto out;
	}
	check(!fastrpc_direct_config_parse(&fixture->fastrpc, &direct) &&
			  direct.has_region && direct.region_fixed &&
			  direct.region_size == 0x200000 &&
			  direct.alloc_start == 0x90000000 &&
			  direct.alloc_end == 0x90200000,
	      "parse a fixed reserved-memory reg tuple");
	check(!fastrpc_test_fixed_pool_allocation(),
	      "fit a fixed reserved-memory pool without an alignment overrun");
	check(!fastrpc_test_pool_release_failure(),
	      "retain an assigned pool when secure ownership restore fails");
	check(!fastrpc_test_orphan_release_race(),
	      "release an orphan channel only once when reaping races with close");
	check(!fastrpc_test_open_release_race(),
	      "release a channel after open allocation fails during removal");
	check(!fastrpc_test_timeout_retention(),
	      "retain a timed-out context until a response completes it");
	check(!fastrpc_test_dma_table_ownership(),
	      "keep a DMA record owned by a different descriptor table");
	check(!fastrpc_test_dma_table_exec(),
	      "drop only the DMA records whose descriptors an exec closed");
	check(!fastrpc_test_dma_table_reclaim(),
	      "drop DMA records when their descriptor table is destroyed");
	check(!fastrpc_test_remove_devfs_busy(),
	      "retain a devfs registration while a binder is active");
	check(!fastrpc_test_devfs_terminal_error(),
	      "finish channel cleanup after a permanent devfs error");
	if (fdt_setprop(fixture->tree, config_node, "memory-region",
			&dynamic_mem, sizeof(dynamic_mem))) {
		r = EINVAL;
		goto out;
	}

	if (fdt_setprop_empty(fixture->tree, config_node, "qcom,vmids")) {
		r = EINVAL;
		goto out;
	}
	check(fastrpc_direct_config_parse(&fixture->fastrpc, &direct) ==
		  EINVAL,
	      "reject an empty FastRPC VMID list");
	if (fdt_delprop(fixture->tree, config_node, "qcom,vmids")) {
		r = EINVAL;
		goto out;
	}
	check(!fastrpc_direct_config_parse(&fixture->fastrpc, &direct) &&
		  !direct.vmcount && direct.has_region,
	      "allow a direct-mapping pool without VMIDs");
	fixture->fastrpc.node = of_path_offset(
	    fixture->tree, "/remoteproc/glink-edge/fastrpc");
	fixture->glink.node =
	    of_path_offset(fixture->tree, "/remoteproc/glink-edge");
	fixture->vendor.node =
	    of_path_offset(fixture->tree, "/qcom,msm_fastrpc");
	if (fixture->fastrpc.node < 0 || fixture->glink.node < 0 ||
	    fixture->vendor.node < 0) {
		r = EINVAL;
		goto out;
	}
	check(!fastrpc_select_iommu_node(&fixture->fastrpc,
					 FASTRPC_DOMAIN_SDSP, &iommu_node) &&
		  of_node_get_fdt(&iommu_node) == fixture->tree &&
		  iommu_node.node ==
		      of_path_offset(
			  fixture->tree,
			  "/remoteproc/glink-edge/fastrpc/compute-cb@0"),
	      "select the FastRPC compute context bank");
	check(!fastrpc_select_iommu_node(&fixture->glink,
					 FASTRPC_DOMAIN_SDSP, &iommu_node) &&
		  of_node_get_fdt(&iommu_node) == fixture->tree &&
		  iommu_node.node ==
		      of_path_offset(
			  fixture->tree,
			  "/qcom,msm_fastrpc/qcom,msm_fastrpc_compute_cb2"),
	      "select the vendor SDSP context bank by label");
	check(!fastrpc_select_iommu_node(&fixture->glink,
					 FASTRPC_DOMAIN_CDSP, &iommu_node) &&
		  iommu_node.node ==
		      of_path_offset(
			  fixture->tree,
			  "/qcom,msm_fastrpc/qcom,msm_fastrpc_compute_cb1"),
	      "select the vendor CDSP context bank by label");
	check(fastrpc_select_iommu_node(&fixture->glink,
					FASTRPC_DOMAIN_MDSP,
					&iommu_node) == ENOENT,
	      "do not guess a vendor context bank for a missing domain");
	unsigned int matched = 0;

	for (size_t i = 0; i < ARRAY_SIZE(advertised); i++)
		if (fastrpc_channel_match(&fixture->fastrpc, advertised[i]))
			matched++;
	check(matched == 2 &&
		  fastrpc_channel_match(&fixture->fastrpc,
					"fastrpcglink-apps-dsp") &&
		  fastrpc_channel_match(&fixture->fastrpc,
					"fastrpcsmd-apps-dsp") &&
		  !fastrpc_channel_match(&fixture->fastrpc,
					 "apr_audio_svc"),
	      "match the advertised FastRPC GLINK and SMD channels");
	int node =
	    of_path_offset(fixture->tree, "/remoteproc/glink-edge/fastrpc");

	if (fdt_delprop(fixture->tree, node, "qcom,smd-channels") ||
	    fdt_setprop_empty(fixture->tree, node, "qcom,glink-channels")) {
		r = EINVAL;
		goto out;
	}
	check(!fastrpc_channel_match(&fixture->fastrpc,
				     "fastrpcglink-apps-dsp"),
	      "reject an empty advertised channel list");
	if (fdt_delprop(fixture->tree, node, "qcom,glink-channels") ||
	    fdt_delprop(fixture->tree, node, "label")) {
		r = EINVAL;
		goto out;
	}
	check(!fastrpc_channel_match(&fixture->fastrpc,
				     "fastrpcsmd-apps-dsp"),
	      "reject a missing advertised channel list");
	check(!fastrpc_select_domain(&fixture->fastrpc, &domain) &&
		  domain.domain == FASTRPC_DOMAIN_SDSP,
	      "infer SDSP from the SLPI remoteproc ancestry");
	check(FASTRPC_SCALARS_INBUFS(scalars) == 1 &&
		  FASTRPC_SCALARS_OUTBUFS(scalars) == 1 &&
		  FASTRPC_SCALARS_LENGTH(scalars) == 2,
	      "decode input and output scalar counts");
	check(FASTRPC_SCALARS(0, 1, 1) == 0x10100U &&
		  FASTRPC_SENSORS_PD == 2U,
	      "encode the sensors capability query handle and method");
	check(fastrpc_invoke_allowed(false, true, FASTRPC_DSP_UTILITIES_HANDLE) &&
		  !fastrpc_invoke_allowed(false, true, FASTRPC_INIT_HANDLE) &&
		  !fastrpc_invoke_allowed(false, false,
					   FASTRPC_DSP_UTILITIES_HANDLE) &&
		  fastrpc_invoke_allowed(true, false, FASTRPC_INIT_HANDLE),
	      "leave static utility calls to the remote policy for userspace");
	check(fastrpc_remote_status(0) == 0 &&
			  fastrpc_remote_status(-EPERM) == -EPERM &&
			  fastrpc_remote_status(17) == 17 &&
			  fastrpc_remote_status(INT32_MIN) == INT32_MIN &&
			  fastrpc_remote_status(FASTRPC_DSP_UNSUPPORTED_API) ==
			      -EOPNOTSUPP,
		      "preserve remote status and unsupported-API translation");
	intn_t ioctl_result = 0;

	check(fastrpc_remote_result(17, &ioctl_result) == 0 &&
			  ioctl_result == 17 &&
			  fastrpc_remote_result(INT32_MAX, &ioctl_result) == 0 &&
			  ioctl_result == INT32_MAX &&
			  fastrpc_remote_result(-EPERM, &ioctl_result) == EPERM &&
			  fastrpc_remote_result(
			      fastrpc_remote_status(FASTRPC_DSP_UNSUPPORTED_API),
			      &ioctl_result) == EOPNOTSUPP &&
			  fastrpc_remote_result(INT32_MIN, &ioctl_result) == EIO,
		      "deliver positive results and map negative status to errno");
	size_t array_size = 0;

	check(fastrpc_user_range_valid(VIRT_USER_START, 1) &&
			  fastrpc_user_range_valid((uint64_t)VIRT_USER_END - 4U, 4) &&
			  !fastrpc_user_range_valid((uint64_t)VIRT_USER_START - 1U,
						    1) &&
			  !fastrpc_user_range_valid((uint64_t)VIRT_USER_END, 1) &&
			  !fastrpc_user_range_valid((uint64_t)VIRT_USER_END - 1U,
						    2) &&
			  !fastrpc_user_range_valid(UINT64_MAX, 2) &&
			  !fastrpc_user_range_valid(VIRT_USER_START, 0),
		      "accept only non-wrapping user ranges in the user half");
	check(fastrpc_user_array_size(FASTRPC_MAX_ARGS,
				      sizeof(struct fastrpc_invoke_args),
				      &array_size) &&
			  array_size ==
			      FASTRPC_MAX_ARGS *
				  sizeof(struct fastrpc_invoke_args) &&
			  !fastrpc_user_array_size(2, SIZE_MAX, &array_size),
		      "reject overflowing invoke argument arrays");
	check(!fastrpc_user_buffer_check(VIRT_USER_START, 16, -1) &&
			  fastrpc_user_buffer_check(0, 0, -1) == 0 &&
			  fastrpc_user_buffer_check(UINT64_MAX - 7U, 16, -1) ==
			      EFAULT &&
			  fastrpc_user_buffer_check(VIRT_USER_START, 16, 0) ==
			      ENOTSUP &&
			  fastrpc_user_buffer_check(
			      VIRT_USER_START, FASTRPC_MAX_BUFFER_SIZE + 1U,
			      -1) == E2BIG,
		      "reject wrapped buffers and non-inline invoke fds");
	struct fastrpc_ioctl_capability capability = {
	    .attribute_id = 1,
	    .reserved = {0, 0, 0, 0},
	};

	check(fastrpc_capability_reserved_zero(&capability) &&
			  !fastrpc_capability_reserved_zero(NULL),
		      "accept a capability query with zero reserved fields");
	capability.unused = 1;
	check(!fastrpc_capability_reserved_zero(&capability),
		      "reject a nonzero capability compatibility field");
	capability.unused = 0;
	capability.reserved[3] = 1;
	check(!fastrpc_capability_reserved_zero(&capability),
		      "reject a nonzero capability reserved word");
	check(fastrpc_ioctl_supported(FASTRPC_IOCTL_ALLOC_DMA_BUFF) &&
			  fastrpc_ioctl_supported(FASTRPC_IOCTL_FREE_DMA_BUFF) &&
			  fastrpc_ioctl_supported(FASTRPC_IOCTL_INVOKE) &&
			  fastrpc_ioctl_supported(FASTRPC_IOCTL_INIT_ATTACH) &&
			  fastrpc_ioctl_supported(FASTRPC_IOCTL_INIT_ATTACH_SNS) &&
			  fastrpc_ioctl_supported(FASTRPC_IOCTL_GET_DSP_INFO) &&
			  !fastrpc_ioctl_supported(_IO('R', 5)) &&
			  !fastrpc_ioctl_supported(_IO('R', 6)) &&
			  !fastrpc_ioctl_supported(_IO('R', 7)) &&
			  !fastrpc_ioctl_supported(_IO('R', 9)) &&
			  !fastrpc_ioctl_supported(_IO('R', 10)) &&
			  !fastrpc_ioctl_supported(_IO('R', 11)) &&
			  !fastrpc_ioctl_supported(_IO('R', 12)),
		      "expose no unsupported create or mapping ioctls");
	check(fastrpc_node_permissions(),
	      "restrict synthetic FastRPC node to its group");
	check(fastrpc_device_mode(true) == 0600 &&
			  !(fastrpc_device_mode(true) & 0077) &&
			  fastrpc_device_mode(false) == 0660,
		      "restrict FastRPC channel modes");
	uint32_t info_value, info_length, info_output;

	check(!fastrpc_dsp_info_lengths(FASTRPC_MAX_DSP_ATTRIBUTES,
					 &info_value, &info_length,
					 &info_output) &&
		  info_value == FASTRPC_MAX_DSP_ATTRIBUTES - 1U &&
		  info_length == sizeof(uint32_t) &&
		  info_output == (FASTRPC_MAX_DSP_ATTRIBUTES - 1U) *
					 sizeof(uint32_t),
	      "size the DSP capability query as 256 words");
	check(fastrpc_dsp_info_lengths(1, &info_value, &info_length,
				       &info_output) == EINVAL &&
		  fastrpc_dsp_info_lengths(FASTRPC_MAX_DSP_ATTRIBUTES + 1U,
					    &info_value, &info_length,
					    &info_output) ==
		      EINVAL,
	      "reject DSP capability queries without an output word");
	r = fastrpc_protocol_layout_init(&layout, payload, 2048U, scalars,
					ARRAY_SIZE(buffers));
	if (r)
		goto out;
	check(layout.nscalars == 2 && layout.page_count == 2 &&
		  layout.metadata_size == 468 && layout.payload_size == 512,
	      "lay out metadata and align the remote payload");
	check((uint8_t *)layout.pages == payload + 48 &&
		  (uint8_t *)layout.fdlist == payload + 80 &&
		  (uint8_t *)layout.crclist == payload + 208 &&
		  (uint8_t *)layout.poll == payload + 464,
	      "place the FD, CRC and poll trailers where the DSP expects them");
	check(!fastrpc_protocol_populate(&layout,
					 scalars,
					 buffers,
					 ARRAY_SIZE(buffers),
					 pages,
					 ARRAY_SIZE(buffers)),
	      "populate request buffers and page lists");
	check(layout.args[0].buf.pv == buffers[0].remote_address &&
		  layout.args[0].buf.length == 3 &&
		  layout.invokes[0].count == 1 &&
		  layout.invokes[0].first_page == 0 &&
		  layout.pages[0].address == pages[0] &&
		  layout.pages[0].size == PAGE_SIZE &&
		  layout.args[1].buf.pv == buffers[1].remote_address &&
		  layout.args[1].buf.length == 5 &&
		  layout.invokes[1].count == 1 &&
		  layout.invokes[1].first_page == 1 &&
		  layout.pages[1].address == pages[1] &&
		  layout.pages[1].size == PAGE_SIZE,
	      "encode one translated contiguous region per buffer");
	uint64_t context = fastrpc_context_id(7, 0x1234, 2);

	check(context == UINT64_C(0x12340702) &&
		  fastrpc_context_slot(context) == 7 &&
		  fastrpc_context_sequence(context) == 0x1234,
	      "encode context slot, sequence and process domain");
	response.ctx = context;
	response.result = 17;
	int32_t remote_result = 0;

	check(!fastrpc_protocol_response(
		  context, &response, sizeof(response), &remote_result) &&
		  remote_result == 17,
	      "accept the matching response");
	check(fastrpc_protocol_response(
		  context, &response, sizeof(response) - 1, &remote_result) ==
		  EINVAL,
	      "reject a truncated response");
	check(fastrpc_protocol_response(context + UINT64_C(0x10000),
					&response,
					sizeof(response),
					&remote_result) == ESTALE,
	      "reject a stale context response");
	response.ctx = FASTRPC_DSP_PD_NOTIFY_CTX;
	check(fastrpc_protocol_response(
		  context, &response, sizeof(response), &remote_result) ==
		  ENOENT,
	      "drop a protection-domain notification");
	check(fastrpc_protocol_layout_init(
		  &layout,
		  payload,
		  2048U,
		  FASTRPC_SCALARS(1, FASTRPC_MAX_ARGS, 1),
		  1) == EINVAL,
	      "reject an oversized scalar list");
	fastrpc_protocol_buffer bad = {
	    .remote_address = 0,
	    .length = 1,
	};
	r = fastrpc_protocol_layout_init(&layout, payload, 2048U,
					FASTRPC_SCALARS(1, 1, 0), 1);
	if (r)
		goto out;
	check(fastrpc_protocol_populate(
		  &layout, FASTRPC_SCALARS(1, 1, 0), &bad, 1, pages, 1) ==
		  EINVAL,
	      "reject a buffer without a remote address");
	bad = (fastrpc_protocol_buffer){
	    .remote_address = UINT64_C(0x10000000),
	    .length = SIZE_MAX,
	};
	check(fastrpc_protocol_populate(
		  &layout, FASTRPC_SCALARS(1, 1, 0), &bad, 1, pages, 1) ==
		  EOVERFLOW,
	      "reject a buffer length that overflows page alignment");
	r = 0;
#undef check
out:
	log_info(
	    "QCOM FastRPC self test: %u passed, %u failed", passed, failed);
	free(payload);
	free(fixture);
	return r ?: failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(qcom_fastrpc,
			 "qcom-fastrpc",
			 "Qualcomm FastRPC protocol and binding",
			 qcom_fastrpc_selftest,
			 SELFTEST_DEFAULT);
