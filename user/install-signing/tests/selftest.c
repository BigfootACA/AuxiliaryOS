/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <auxinstall/manifest.h>
#include <install/signing.h>
#include <stdio.h>
#include <string.h>
#include "auxinstall-vectors.h"

static unsigned passed, failed, lookups;

static void check(int ok, const char *name)
{
	printf("install signing selftest: %s: %s\n", ok ? "ok" : "FAIL", name);
	if (ok)
		passed++;
	else
		failed++;
}

static int lookup(void *context, const uint8_t id[AUX_INSTALL_KEY_ID_SIZE],
	uint8_t public_key[AUX_INSTALL_PUBLIC_KEY_SIZE])
{
	static const uint8_t expected[AUX_INSTALL_KEY_ID_SIZE] = {
		0xa1, 0x81, 0x12, 0xb0, 0xb7, 0xb4, 0x22, 0x5f,
	};
	(void)context;
	lookups++;
	if (memcmp(id, expected, sizeof(expected)))
		return AUX_INSTALL_E_KEY;
	memcpy(public_key, v_manifest_public, AUX_INSTALL_PUBLIC_KEY_SIZE);
	return AUX_INSTALL_OK;
}

static void test_legacy_rejection(void)
{
	static const unsigned char legacy[] =
		"AUXINSTALL1\ntest-key\n7\n2\n64\n{}"
		"0000000000000000000000000000000000000000000000000000000000000000";
	struct aux_install_manifest manifest;

	lookups = 0;
	check(aux_install_manifest_verify(legacy, sizeof(legacy) - 1, 0, lookup, NULL,
					 &manifest) == AUX_INSTALL_E_FORMAT && !lookups,
		"legacy P-256 envelope is rejected");
}

static void test_auxinstall_vector(void)
{
	struct aux_install_manifest manifest;
	struct aux_install_artifact artifact;
	unsigned char damaged[sizeof(v_manifest)];

	lookups = 0;
	check(!install_manifest_verify(v_manifest, sizeof(v_manifest), 6, lookup, NULL,
				      &manifest) && manifest.version == 7 &&
		      manifest.artifact_count == 5 && lookups == 1,
		"AUXINSTALL1 Ed25519 vector verifies through libauxinstall");
	check(!aux_install_manifest_artifact(&manifest, 0, &artifact) &&
	      artifact.role == AUX_INSTALL_ROLE_BOOT_IMAGE &&
	      artifact.target_partition.size && artifact.partition_bytes == artifact.plain_size + 4096 &&
	      memcmp(artifact.partition_sha256, artifact.image_sha256,
		      AUX_INSTALL_SHA256_SIZE),
	      "boot-image carries padded partition metadata");
	check(!aux_install_manifest_verify(v_partition_image, sizeof(v_partition_image), 6, lookup,
					  NULL, &manifest) && manifest.artifact_count == 1 &&
	      !aux_install_manifest_artifact(&manifest, 0, &artifact) &&
	      artifact.role == AUX_INSTALL_ROLE_PARTITION_IMAGE && artifact.target_partition.size &&
	      artifact.partition_bytes == artifact.plain_size + 4096,
	      "partition-image carries padded partition metadata");
	check(aux_install_manifest_verify(v_manifest, sizeof(v_manifest), 7, lookup, NULL,
					 &manifest) == AUX_INSTALL_E_ROLLBACK,
		"manifest at the durable floor is rejected");
	memcpy(damaged, v_manifest, sizeof(damaged));
	damaged[sizeof(damaged) - 1] ^= 1;
	check(aux_install_manifest_verify(damaged, sizeof(damaged), 0, lookup, NULL,
					 &manifest) == AUX_INSTALL_E_SIGNATURE,
		"tampered AUXINSTALL1 signature is rejected");
}

int main(void)
{
	test_legacy_rejection();
	test_auxinstall_vector();
	printf("install signing selftest: %u passed, %u failed\n", passed, failed);
	return failed ? 1 : 0;
}
