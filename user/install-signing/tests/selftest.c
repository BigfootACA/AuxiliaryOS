/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <auxinstall/manifest.h>
#include <install/signing.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "auxinstall-vectors.h"

#ifndef INSTALL_SIGNING_SELFTEST_TRUST_ROOT
#error "selftest trust root is not defined"
#endif
#define TRUST_ROOT INSTALL_SIGNING_SELFTEST_TRUST_ROOT
#define TRUST_ALT "/tmp/install-trust-alt.d"
#define TRUST_REAL "/tmp/install-trust-real.d"
#define TRUST_LINK "/tmp/install-trust-link.d"
#define KEY_NAME "a18112b0b7b4225f"
#define KEY_REAL_NAME "a18112b0b7b4225f.real"
#define KEY_PATH TRUST_ROOT "/" KEY_NAME
#define KEY_ALT_PATH TRUST_ALT "/" KEY_NAME
#define KEY_REAL_PATH TRUST_ROOT "/" KEY_REAL_NAME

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

static int write_fixture(const char *path, const void *data, size_t size, mode_t mode)
{
	const uint8_t *bytes = data;
	size_t offset = 0;
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);

	if (fd < 0)
		return -1;
	if (fchmod(fd, mode) < 0 || fchown(fd, 0, 0) < 0)
		goto fail;
	while (offset < size) {
		ssize_t written = write(fd, bytes + offset, size - offset);

		if (written <= 0)
			goto fail;
		offset += (size_t)written;
	}
	close(fd);
	return 0;
fail:
	close(fd);
	return -1;
}

static void cleanup_fixture(void)
{
	unlink(TRUST_ROOT);
	unlink(KEY_PATH);
	unlink(KEY_ALT_PATH);
	unlink(KEY_REAL_PATH);
	rmdir(KEY_PATH);
	rmdir(TRUST_ALT);
	rmdir(KEY_REAL_PATH);
	unlink(TRUST_LINK);
	unlink(TRUST_REAL "/" KEY_NAME);
	rmdir(TRUST_ROOT);
	rmdir(TRUST_LINK);
	rmdir(TRUST_REAL);
}

static int setup_fixture(void)
{
	cleanup_fixture();
	if (mkdir(TRUST_ROOT, 0755) < 0 ||
	    write_fixture(KEY_PATH, v_manifest_public, AUX_INSTALL_PUBLIC_KEY_SIZE, 0444) < 0 ||
	    chmod(TRUST_ROOT, 0555) < 0)
		return -1;
	return 0;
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

static void test_trustd_fixture(void)
{
	struct aux_install_manifest manifest;
	struct aux_install_artifact artifact;
	unsigned char damaged[sizeof(v_manifest)];
	static const uint8_t short_key[AUX_INSTALL_PUBLIC_KEY_SIZE - 1];
	static const uint8_t long_key[AUX_INSTALL_PUBLIC_KEY_SIZE + 1];

	check(!setup_fixture() &&
	      !install_manifest_verify_trustd(v_manifest, sizeof(v_manifest), 6, &manifest) &&
	      manifest.version == 7 &&
	      manifest.artifact_count == 5,
	      "AUXINSTALL1 vector verifies through trust.d");
	check(mkdir(TRUST_ALT, 0755) == 0 &&
	      write_fixture(KEY_ALT_PATH, v_manifest_public,
			    AUX_INSTALL_PUBLIC_KEY_SIZE, 0444) == 0 &&
	      chmod(TRUST_ALT, 0555) == 0 &&
	      install_manifest_verify_trustd_selftest(v_manifest, sizeof(v_manifest), 0,
						      TRUST_ALT, &manifest) == AUX_INSTALL_E_KEY,
	      "alternate absolute trust root is rejected");
	check(install_manifest_verify_trustd_selftest(v_manifest, sizeof(v_manifest), 0,
						      TRUST_ROOT "/../install-trust.d",
						      &manifest) ==
		      AUX_INSTALL_E_KEY,
	      "trust root with parent traversal is rejected");
	check(symlink(TRUST_ROOT, TRUST_LINK) == 0 &&
	      install_manifest_verify_trustd_selftest(v_manifest, sizeof(v_manifest), 0,
						      TRUST_LINK, &manifest) == AUX_INSTALL_E_KEY,
	      "alternate symlink trust root is rejected");
	unlink(TRUST_LINK);
	unlink(KEY_ALT_PATH);
	rmdir(TRUST_ALT);
	check(!aux_install_manifest_artifact(&manifest, 0, &artifact) &&
	      artifact.role == AUX_INSTALL_ROLE_BOOT_IMAGE && artifact.target_partition.size &&
	      artifact.partition_bytes == artifact.plain_size + 4096 &&
	      memcmp(artifact.partition_sha256, artifact.image_sha256, AUX_INSTALL_SHA256_SIZE),
	      "boot-image carries padded partition metadata");
	check(!install_manifest_verify_trustd(v_partition_image, sizeof(v_partition_image), 6,
					      &manifest) && manifest.artifact_count == 1 &&
	      !aux_install_manifest_artifact(&manifest, 0, &artifact) &&
	      artifact.role == AUX_INSTALL_ROLE_PARTITION_IMAGE && artifact.target_partition.size &&
	      artifact.partition_bytes == artifact.plain_size + 4096,
	      "partition-image carries padded partition metadata");

	memcpy(damaged, v_manifest, sizeof(damaged));
	memcpy(damaged + sizeof(AUX_INSTALL_MANIFEST_MAGIC) - 1, "deadbeefdeadbeef", 16);
	check(install_manifest_verify_trustd(damaged, sizeof(damaged), 0, &manifest) ==
	      AUX_INSTALL_E_KEY, "unknown key ID is rejected");

	check(chmod(TRUST_ROOT, 0755) == 0 && rename(KEY_PATH, KEY_REAL_PATH) == 0 &&
	      symlink(KEY_REAL_NAME, KEY_PATH) == 0 && chmod(TRUST_ROOT, 0555) == 0 &&
	      install_manifest_verify_trustd(v_manifest, sizeof(v_manifest), 0, &manifest) ==
		      AUX_INSTALL_E_KEY,
	      "fixed-root key symlink is rejected");
	cleanup_fixture();

	check(mkdir(TRUST_REAL, 0755) == 0 &&
	      write_fixture(TRUST_REAL "/" KEY_NAME, v_manifest_public,
			     AUX_INSTALL_PUBLIC_KEY_SIZE, 0444) == 0 &&
	      chmod(TRUST_REAL, 0555) == 0 &&
	      symlink(TRUST_REAL, TRUST_ROOT) == 0 &&
	      install_manifest_verify_trustd(v_manifest, sizeof(v_manifest), 0, &manifest) ==
		      AUX_INSTALL_E_KEY,
	      "fixed trust.d directory symlink is rejected");
	cleanup_fixture();

	check(!setup_fixture() && chmod(TRUST_ROOT, 0755) == 0 &&
	      install_manifest_verify_trustd(v_manifest, sizeof(v_manifest), 0, &manifest) ==
		      AUX_INSTALL_E_KEY,
	      "writable trust.d directory is rejected");
	check(chmod(TRUST_ROOT, 0555) == 0 && chmod(KEY_PATH, 0644) == 0 &&
	      install_manifest_verify_trustd(v_manifest, sizeof(v_manifest), 0, &manifest) ==
		      AUX_INSTALL_E_KEY,
	      "writable key is rejected");
	check(chown(TRUST_ROOT, 1, 1) == 0 &&
		      install_manifest_verify_trustd(v_manifest, sizeof(v_manifest), 0,
						      &manifest) == AUX_INSTALL_E_KEY,
		      "non-root trust.d directory is rejected");
	check(chown(TRUST_ROOT, 0, 0) == 0 && chmod(TRUST_ROOT, 0555) == 0 &&
		      chmod(KEY_PATH, 0444) == 0 && chown(KEY_PATH, 1, 1) == 0 &&
		      install_manifest_verify_trustd(v_manifest, sizeof(v_manifest), 0,
						      &manifest) == AUX_INSTALL_E_KEY,
		      "non-root key is rejected");
	cleanup_fixture();

	check(mkdir(TRUST_ROOT, 0755) == 0 && mkdir(KEY_PATH, 0755) == 0 &&
	      chmod(TRUST_ROOT, 0555) == 0 &&
	      install_manifest_verify_trustd(v_manifest, sizeof(v_manifest), 0, &manifest) ==
		      AUX_INSTALL_E_KEY,
	      "fixed-root directory key is rejected");
	cleanup_fixture();

	check(mkdir(TRUST_ROOT, 0755) == 0 &&
	      mknod(KEY_PATH, S_IFCHR | 0444, makedev(1, 3)) == 0 &&
	      chmod(TRUST_ROOT, 0555) == 0 &&
	      install_manifest_verify_trustd(v_manifest, sizeof(v_manifest), 0, &manifest) ==
		      AUX_INSTALL_E_KEY,
	      "fixed-root special-file key is rejected");
	cleanup_fixture();

	check(!setup_fixture() && chmod(TRUST_ROOT, 0755) == 0 &&
	      write_fixture(KEY_PATH, short_key, sizeof(short_key), 0444) == 0 &&
	      chmod(TRUST_ROOT, 0555) == 0 &&
	      install_manifest_verify_trustd(v_manifest, sizeof(v_manifest), 0, &manifest) ==
		      AUX_INSTALL_E_KEY,
	      "short key read is rejected");
	check(chmod(TRUST_ROOT, 0755) == 0 &&
	      write_fixture(KEY_PATH, long_key, sizeof(long_key), 0444) == 0 &&
	      chmod(TRUST_ROOT, 0555) == 0 &&
	      install_manifest_verify_trustd(v_manifest, sizeof(v_manifest), 0, &manifest) ==
		      AUX_INSTALL_E_KEY,
	      "fixed-root oversized key is rejected");
	cleanup_fixture();
}

static void test_exact_read_short(void)
{
	int fds[2] = {-1, -1};
	uint8_t buffer[AUX_INSTALL_PUBLIC_KEY_SIZE];
	ssize_t written;

	if (pipe(fds) < 0) {
		check(0, "create exact-read pipe");
		return;
	}
	written = write(fds[1], v_manifest_public, AUX_INSTALL_PUBLIC_KEY_SIZE - 1);
	close(fds[1]);
	fds[1] = -1;
	check(written == AUX_INSTALL_PUBLIC_KEY_SIZE - 1 &&
		      install_signing_read_exact(fds[0], buffer, sizeof(buffer)) == AUX_INSTALL_E_KEY,
		      "exact key read rejects partial pipe then EOF");
	close(fds[0]);
}

static void test_parser_failures(void)
{
	struct aux_install_manifest manifest;
	unsigned char damaged[sizeof(v_manifest)];

	check(install_manifest_verify(v_manifest, sizeof(v_manifest), 7, lookup, NULL,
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
	test_exact_read_short();
	test_trustd_fixture();
	test_parser_failures();
	cleanup_fixture();
	printf("install signing selftest: %u passed, %u failed\n", passed, failed);
	return failed ? 1 : 0;
}
