// SPDX-License-Identifier: LGPL-3.0-or-later

#include"../../drivers/soc/qcom/llcc/llcc-internal.h"
#include<kernel/tests/selftest.h>

#define SCT_HEADER_SIZE 64U
#define SCT_DESC_SIZE 8U
#define SCT_DONE 0x00534354444f4e45ULL
#define SCT_FAIL 0x005343544641494cULL
#define SCT_ACT_ON_BOOT 25U

static unsigned int passed, failed;

static void check(bool good, const char *message)
{
	if (good) {
		passed++;
		return;
	}
	failed++;
	log_error("FAIL: %s", message);
}

static void put_le32(uint8_t *buffer, size_t offset, uint32_t value)
{
	buffer[offset] = (uint8_t)value;
	buffer[offset + 1] = (uint8_t)(value >> 8);
	buffer[offset + 2] = (uint8_t)(value >> 16);
	buffer[offset + 3] = (uint8_t)(value >> 24);
}

static void put_le64(uint8_t *buffer, size_t offset, uint64_t value)
{
	put_le32(buffer, offset, (uint32_t)value);
	put_le32(buffer, offset + 4, (uint32_t)(value >> 32));
}

static void sct_header(uint8_t *buffer, uint64_t status, unsigned version, unsigned count,
		       unsigned scid_max)
{
	memzero(buffer, 512);
	put_le64(buffer, 0, status);
	put_le64(buffer, 8, version);
	put_le64(buffer, 16, 7);
	put_le64(buffer, 24, 9);
	buffer[32] = 1;
	memcpy(buffer + 33, "test-sct", 8);
	put_le32(buffer, 56, count);
	put_le32(buffer, 60, scid_max);
}

static void sct_desc(uint8_t *buffer, unsigned index, unsigned slice_id, unsigned usecase_id,
		     bool active_on_boot)
{
	size_t offset = SCT_HEADER_SIZE + index * SCT_DESC_SIZE;
	uint32_t properties = active_on_boot ? BIT(SCT_ACT_ON_BOOT) : 0;

	buffer[offset] = (uint8_t)slice_id;
	buffer[offset + 1] = (uint8_t)(slice_id >> 8);
	buffer[offset + 2] = (uint8_t)usecase_id;
	buffer[offset + 3] = (uint8_t)(usecase_id >> 8);
	put_le32(buffer, offset + 4, properties);
}

static void test_firmware_sct(void)
{
	uint8_t buffer[512];
	llcc_firmware_slices slices = {0};
	device dev = {0};

	sct_header(buffer, SCT_DONE, 1, 2, 16);
	sct_desc(buffer, 0, 1, 0x101, true);
	sct_desc(buffer, 1, 2, 0x102, false);
	check(llcc_sct_import(&dev, buffer, sizeof(buffer), &slices) == 0,
	      "import a valid firmware SCT");
	check(slices.count == 2, "import every firmware descriptor");
	check(slices.slices[0].slice_id == 1 && slices.slices[0].usecase_id == 0x101,
	      "import the firmware SCID and UID");
	check(slices.slices[0].max_cap == 0, "keep an unknown firmware slice size unknown");
	check(slices.active_on_boot[0] && !slices.active_on_boot[1],
	      "preserve the firmware activate-on-boot flag");
	llcc_firmware_slices_free(&slices);
	check(!slices.slices && !slices.count, "release imported firmware slices");

	sct_header(buffer, SCT_DONE, 1, 2, 16);
	sct_desc(buffer, 0, 1, 0x101, false);
	sct_desc(buffer, 1, 1, 0x102, false);
	check(llcc_sct_import(&dev, buffer, sizeof(buffer), &slices) == EINVAL,
	      "reject duplicate firmware SCIDs");
	llcc_firmware_slices_free(&slices);

	sct_header(buffer, SCT_DONE, 1, 2, 16);
	sct_desc(buffer, 0, 1, 0x101, false);
	sct_desc(buffer, 1, 2, 0x101, false);
	check(llcc_sct_import(&dev, buffer, sizeof(buffer), &slices) == EINVAL,
	      "reject duplicate firmware UIDs");
	llcc_firmware_slices_free(&slices);

	sct_header(buffer, SCT_DONE, 2, 2, 16);
	sct_desc(buffer, 0, 1, 0x101, false);
	sct_desc(buffer, 1, 2, 0x102, false);
	check(llcc_sct_import(&dev, buffer, sizeof(buffer), &slices) == EINVAL,
	      "reject an unknown firmware SCT version");

	sct_header(buffer, SCT_FAIL, 1, 2, 16);
	check(llcc_sct_import(&dev, buffer, sizeof(buffer), &slices) == EINVAL,
	      "reject a failed firmware SCT");

	sct_header(buffer, 0, 1, 2, 16);
	check(llcc_sct_import(&dev, buffer, sizeof(buffer), &slices) == EINVAL,
	      "reject an unknown firmware SCT status");

	sct_header(buffer, SCT_DONE, 1, 17, 16);
	check(llcc_sct_import(&dev, buffer, sizeof(buffer), &slices) == EINVAL,
	      "reject a descriptor count above the SCID maximum");

	sct_header(buffer, SCT_DONE, 1, 200, 256);
	check(llcc_sct_import(&dev, buffer, sizeof(buffer), &slices) == ERANGE,
	      "reject descriptors beyond the mapped SCT");

	check(llcc_sct_import(&dev, buffer, SCT_HEADER_SIZE - 1, &slices) == ERANGE,
	      "reject a short firmware SCT header");

	sct_header(buffer, SCT_DONE, 1, 0, 16);
	check(llcc_sct_import(&dev, buffer, sizeof(buffer), &slices) == 0 && !slices.count,
	      "accept an empty firmware SCT");
	llcc_firmware_slices_free(&slices);
}

static const u32 test_reg_offsets[] = {
	[LLCC_COMMON_HW_INFO] = 0x100,
	[LLCC_COMMON_STATUS0] = 0x104,
	[LLCC_TRP_ATTR0_CFG] = 0x108,
	[LLCC_TRP_ATTR1_CFG] = 0x10c,
	[LLCC_TRP_ATTR2_CFG] = 0x110,
	[LLCC_TRP_ATTR3_CFG] = 0x114,
	[LLCC_TRP_SID_DIS_CAP_ALLOC] = 0x118,
	[LLCC_TRP_ALGO_STALE_EN] = 0x11c,
	[LLCC_TRP_ALGO_STALE_CAP_EN] = 0x120,
	[LLCC_TRP_ALGO_MRU0] = 0x124,
	[LLCC_TRP_ALGO_MRU1] = 0x128,
	[LLCC_TRP_ALGO_ALLOC0] = 0x12c,
	[LLCC_TRP_ALGO_ALLOC1] = 0x130,
	[LLCC_TRP_ALGO_ALLOC2] = 0x134,
	[LLCC_TRP_ALGO_ALLOC3] = 0x138,
	[LLCC_TRP_WRS_EN] = 0x13c,
	[LLCC_TRP_WRS_CACHEABLE_EN] = 0x140,
};

static const llcc_slice_config test_slices[] = {
	{
		.usecase_id = 0x42,
		.slice_id = 0,
		.max_cap = 0x100,
	},
};

static const qcom_llcc_config test_config = {
	.sct_data = test_slices,
	.reg_offset = test_reg_offsets,
	.size = ARRAY_SIZE(test_slices),
	.num_banks = 1,
	.no_edac = true,
};

static const qcom_sct_config test_configs = {
	.llcc_config = &test_config,
	.num_config = 1,
};

static uint8_t test_bank[0x22000];
static uint8_t test_broadcast[0x22000];

static void test_static_probe(void)
{
	static uint64_t storage[512];
	static const char compatible[] = "qcom,test-llcc";
	device_mem bank = {
		.base = (uintptr_t)test_bank,
		.length = sizeof(test_bank),
	};
	device_mem broadcast = {
		.base = (uintptr_t)test_broadcast,
		.length = sizeof(test_broadcast),
	};
	of_match match = {
		.compatible = compatible,
		.data = &test_configs,
	};
	qcom_llcc *llcc = zalloc(sizeof(*llcc));
	device dev = {0};
	fdt tree = storage;
	llcc_slice_desc *desc;
	int node;

	check(llcc != NULL, "allocate an LLCC device");
	if (!llcc)
		return;
	memzero(test_bank, sizeof(test_bank));
	memzero(test_broadcast, sizeof(test_broadcast));
	check(!fdt_create_empty_tree(tree, sizeof(storage)), "create an LLCC device tree");
	node = fdt_add_subnode(tree, 0, "llcc");
	check(node >= 0, "add an LLCC node");
	bank.next = &broadcast;
	dev.data = llcc;
	dev.res = &bank;
	dev.of.fdt = &tree;
	dev.of.node = node;
	dev.of.match = &match;
	check(llcc_probe(&dev) == 0, "probe a static LLCC table");
	desc = llcc_slice_getd(0x42);
	check(desc != NULL, "look up a static slice by usecase");
	check(llcc_get_slice_id(desc) == 0, "report the static slice ID");
	check(llcc_get_slice_size(desc) == (size_t)0x100, "report the static slice size");
	check(llcc_slice_activate(desc) == 0, "activate a static slice");
	check(llcc_slice_activate(desc) == 0, "share an active static slice");
	check(llcc_slice_deactivate(desc) == 0, "drop one static slice reference");
	check(llcc_slice_deactivate(desc) == 0, "drop the last static slice reference");
	check(llcc_slice_deactivate(desc) == EALREADY, "reject an inactive static slice");
	llcc_slice_putd(desc);
	check(llcc_remove(&dev) == 0, "remove the static LLCC");
	check(llcc_slice_activate(desc) == ENODEV, "reject activation after LLCC removal");
	llcc_slice_putd(desc);
	free(llcc);
}

static int qcom_llcc_test(void)
{
	llcc_firmware_slices slices = {0};
	device dev = {0};

	passed = failed = 0;
	test_firmware_sct();
	check(llcc_firmware_sct_load(&dev, &slices) != 0,
	      "reject a firmware SCT without a memory-region");
	test_static_probe();
	log_info("Qualcomm LLCC: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(qcom_llcc, "qcom-llcc", "Qualcomm LLCC and firmware SCT",
			 qcom_llcc_test, SELFTEST_ALLOW_ENODEV);
