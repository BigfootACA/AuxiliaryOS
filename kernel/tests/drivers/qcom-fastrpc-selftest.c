// SPDX-License-Identifier: GPL-2.0-only
#define TAG "qcom-fastrpc-test"
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/log.h>
#include <kernel/soc/qcom/fastrpc.h>
#include <kernel/tests/selftest.h>

struct fastrpc_fixture {
	uint32_t storage[1024];
	fdt tree;
	of_node fastrpc;
	of_node glink;
	of_node remote;
	of_node vendor;
};

static int fastrpc_test_tree(struct fastrpc_fixture *fixture)
{
	fdt32_t spec[3] = {
	    cpu_to_fdt32(1), cpu_to_fdt32(0x800), cpu_to_fdt32(2)};
	int root, remote, glink, node, vendor, cb;

	fixture->tree = fixture->storage;
	if (fdt_create_empty_tree(fixture->tree, sizeof(fixture->storage)))
		return EINVAL;
	root = fdt_add_subnode(fixture->tree, 0, "iommu");
	if (root < 0 || fdt_setprop_u32(fixture->tree, root, "phandle", 1) ||
	    fdt_setprop_u32(fixture->tree, root, "#iommu-cells", 2))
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
	node = fdt_add_subnode(fixture->tree, glink, "fastrpc");
	if (node < 0 ||
	    fdt_setprop_string(
		fixture->tree, node, "compatible", "qcom,fastrpc") ||
	    fdt_setprop_string(fixture->tree, node, "label", "sdsp") ||
	    fdt_setprop_string(fixture->tree, node, "qcom,glink-channels",
			       "fastrpcglink-apps-dsp") ||
	    fdt_setprop_string(fixture->tree, node, "qcom,smd-channels",
			       "fastrpcsmd-apps-dsp") ||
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
	node = fdt_path_offset(fixture->tree,
			       "/remoteproc/glink-edge/fastrpc");
	glink = fdt_path_offset(fixture->tree, "/remoteproc/glink-edge");
	remote = fdt_path_offset(fixture->tree, "/remoteproc");
	vendor = fdt_path_offset(fixture->tree, "/qcom,msm_fastrpc");
	if (node < 0 || glink < 0 || remote < 0 || vendor < 0)
		return EINVAL;
	fixture->fastrpc = (of_node){.fdt = &fixture->tree, .node = node};
	fixture->glink = (of_node){.fdt = &fixture->tree, .node = glink};
	fixture->remote = (of_node){.fdt = &fixture->tree, .node = remote};
	fixture->vendor = (of_node){.fdt = &fixture->tree, .node = vendor};
	return 0;
}

static int qcom_fastrpc_selftest(void)
{
	struct fastrpc_fixture *fixture = zalloc(sizeof(*fixture));
	uint8_t *payload = zalloc(2048);
	fastrpc_domain_desc domain;
	of_node iommu_node;
	uint64_t pages[] = {
	    UINT64_C(0x81000000), UINT64_C(0x81001000), UINT64_C(0x82000000)};
	fastrpc_protocol_buffer buffers[] = {
	    {.remote_address = UINT64_C(0x10010000),
	     .length = 3,
	     .fd = -1u,
	     .first_page = 0,
	     .page_count = 2},
	    {.remote_address = UINT64_C(0x10011000),
	     .length = 5,
	     .fd = -1u,
	     .first_page = 2,
	     .page_count = 1},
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
	r = fastrpc_test_tree(fixture);
	if (r)
		goto out;
	r = fastrpc_select_domain(&fixture->fastrpc, &domain);
	check(!r &&
		  domain.domain == FASTRPC_DOMAIN_SDSP && !domain.secure &&
		  !strcmp(domain.name, "sdsp"),
	      "select SDSP from an explicit label");
	check(!fastrpc_select_domain(&fixture->glink, &domain) &&
		  domain.domain == FASTRPC_DOMAIN_SDSP &&
		  !strcmp(domain.name, "sdsp"),
	      "map the legacy dsps GLINK edge to SDSP");
	check(!fastrpc_select_iommu_node(&fixture->fastrpc,
					 FASTRPC_DOMAIN_SDSP, &iommu_node) &&
		  of_node_get_fdt(&iommu_node) == fixture->tree &&
		  iommu_node.node ==
		      fdt_path_offset(
			  fixture->tree,
			  "/remoteproc/glink-edge/fastrpc/compute-cb@0"),
	      "select the FastRPC compute context bank");
	check(!fastrpc_select_iommu_node(&fixture->glink,
					 FASTRPC_DOMAIN_SDSP, &iommu_node) &&
		  of_node_get_fdt(&iommu_node) == fixture->tree &&
		  iommu_node.node ==
		      fdt_path_offset(
			  fixture->tree,
			  "/qcom,msm_fastrpc/qcom,msm_fastrpc_compute_cb2"),
	      "select the vendor SDSP context bank by label");
	check(!fastrpc_select_iommu_node(&fixture->glink,
					 FASTRPC_DOMAIN_CDSP, &iommu_node) &&
		  iommu_node.node ==
		      fdt_path_offset(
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
	    fdt_path_offset(fixture->tree, "/remoteproc/glink-edge/fastrpc");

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
	r = fastrpc_protocol_layout_init(&layout, payload, 2048U, scalars,
					ARRAY_SIZE(pages));
	if (r)
		goto out;
	check(layout.nscalars == 2 && layout.page_count == 3 &&
		  layout.metadata_size == 484 && layout.payload_size == 512,
	      "lay out metadata and align the remote payload");
	check(!fastrpc_protocol_populate(&layout,
					 scalars,
					 buffers,
					 ARRAY_SIZE(buffers),
					 pages,
					 ARRAY_SIZE(pages)),
	      "populate request buffers and page lists");
	check(layout.args[0].buf.pv == buffers[0].remote_address &&
		  layout.args[0].buf.length == 3 &&
		  layout.invokes[0].count == 2 &&
		  layout.invokes[0].first_page == 0 &&
		  layout.pages[0].address == pages[0] &&
		  layout.pages[1].address == pages[1] &&
		  layout.args[1].buf.pv == buffers[1].remote_address &&
		  layout.args[1].buf.length == 5 &&
		  layout.invokes[1].count == 1 &&
		  layout.invokes[1].first_page == 2 &&
		  layout.pages[2].address == pages[2],
	      "encode input and output buffers with translated pages");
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
	    .first_page = 3,
	    .page_count = 1,
	};
	r = fastrpc_protocol_layout_init(&layout, payload, 2048U,
					FASTRPC_SCALARS(1, 1, 0), 3);
	if (r)
		goto out;
	check(fastrpc_protocol_populate(
		  &layout, FASTRPC_SCALARS(1, 1, 0), &bad, 1, pages, 3) ==
		  EINVAL,
	      "reject a page range outside the layout");
	bad = (fastrpc_protocol_buffer){
	    .remote_address = 0,
	    .length = 1,
	    .first_page = UINT32_MAX,
	    .page_count = 4,
	};
	check(fastrpc_protocol_populate(
		  &layout, FASTRPC_SCALARS(1, 1, 0), &bad, 1, pages, 3) ==
		  EINVAL,
	      "reject a page count larger than the layout");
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
