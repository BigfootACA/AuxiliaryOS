// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "qcom-socinfo-test"
#include <defines.h>
#include <errno.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/soc/qcom/smem.h>
#include <kernel/tests/selftest.h>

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

static void put_le32(uint8_t *data, uint32_t value)
{
	data[0] = value;
	data[1] = value >> 8;
	data[2] = value >> 16;
	data[3] = value >> 24;
}

static void test_names(void)
{
	check(!strcmp(qcom_soc_id_name(618), "SM_PAKALA"),
	      "keep the mainline SM8750 ID");
	check(!strcmp(qcom_soc_id_name(660), "SM_KAANAPALI"),
	      "keep the Kaanapali ID");
	check(!strcmp(qcom_soc_id_name(707), "SM_HAWI"),
	      "keep the existing Hawi ID");
	check(!strcmp(qcom_soc_id_name(735), "SM_MAILI"),
	      "name the posted Maili ID");
	check(!qcom_soc_id_name(736), "reject an unassigned ID");
	check(!qcom_soc_id_name(UINT32_MAX), "bound the ID lookup");
}

static void test_code(void)
{
	uint8_t info[184] = {0};
	uint32_t code = 0xffffffff;
	int r;

	r = qcom_socinfo_parse_code(info, sizeof(info), &code);
	check(r == ENOTSUP && code == 0xffffffff,
	      "reject a pre-v16 socinfo before using its feature");
	put_le32(info, 16);
	put_le32(info + 176, 0x10);
	r = qcom_socinfo_parse_code(info, sizeof(info), &code);
	check(!r && code == 0x10, "decode a plain feature code");
	put_le32(info + 176, 0xf5);
	put_le32(info + 180, 0x1234);
	r = qcom_socinfo_parse_code(info, sizeof(info), &code);
	check(!r && code == 0x123400f5U, "decode a product code");
	check(qcom_socinfo_parse_code(info, 3, &code) == EOVERFLOW,
	      "reject a short socinfo header");
	check(qcom_socinfo_parse_code(info, 179, &code) == EOVERFLOW,
	      "reject a truncated feature block");
	put_le32(info + 180, 0x10000);
	check(qcom_socinfo_parse_code(info, sizeof(info), &code) == ERANGE,
	      "reject an oversized product code");
	check(qcom_socinfo_parse_code(NULL, sizeof(info), &code) == EINVAL,
	      "reject a missing socinfo");
	check(qcom_socinfo_parse_code(info, sizeof(info), NULL) == EINVAL,
	      "reject a missing output");
}

static int qcom_socinfo_test(void)
{
	passed = failed = 0;
	test_names();
	test_code();
	log_info("Qualcomm SoC ID: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(qcom_socinfo, "qcom-socinfo",
			 "Qualcomm SoC ID and socinfo decoding",
			 qcom_socinfo_test, SELFTEST_ALLOW_ENODEV);
