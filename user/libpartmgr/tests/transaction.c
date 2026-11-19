#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../transaction.h"

struct fixture {
	uint8_t sectors[4][512];
	unsigned int writes;
	unsigned int fail_write;
	unsigned int corrupt_write;
	int fail_restore;
	uint64_t write_lbas[32];
};

static int read_sector(void *context, uint64_t lba, void *buffer, size_t size)
{
	struct fixture *fixture = context;

	if (lba >= 4 || size != 512)
		return EIO;
	memcpy(buffer, fixture->sectors[lba], size);
	return 0;
}

static int write_sector(void *context, uint64_t lba, const void *buffer, size_t size)
{
	struct fixture *fixture = context;

	if (lba >= 4 || size != 512)
		return EIO;
	fixture->writes++;
	if (fixture->writes <= 32)
		fixture->write_lbas[fixture->writes - 1] = lba;
	if (fixture->writes == fixture->fail_write) {
		memcpy(fixture->sectors[lba], buffer, size / 2);
		return EIO;
	}
	if (fixture->fail_restore && fixture->writes > fixture->fail_write)
		return EIO;
	memcpy(fixture->sectors[lba], buffer, size);
	if (fixture->writes == fixture->corrupt_write)
		fixture->sectors[lba][0] ^= 0xff;
	return 0;
}

static int sync_disk(void *context)
{
	(void)context;
	return 0;
}

static int expect(int condition, const char *message)
{
	if (!condition)
		fprintf(stderr, "FAIL: %s\n", message);
	return !condition;
}

static int test_transaction(unsigned int fail_write, unsigned int corrupt_write,
			    int fail_restore)
{
	struct fixture fixture = { .fail_write = fail_write, .corrupt_write = corrupt_write,
				   .fail_restore = fail_restore };
	struct partmgr_transaction *transaction;
	uint8_t first[512], second[512];
	int failed = 0, error, rollback_error = 0;

	memset(first, 0x41, sizeof(first));
	memset(second, 0x62, sizeof(second));
	transaction = partmgr_transaction_create(512, read_sector, write_sector,
						 sync_disk, &fixture);
	if (!transaction)
		return expect(0, "create transaction");
	failed += expect(!partmgr_transaction_set(transaction, 1, first) &&
			 !partmgr_transaction_set(transaction, 2, second), "stage two sectors");
	error = partmgr_transaction_commit(transaction, &rollback_error);
	if (!fail_write && !corrupt_write) {
		failed += expect(!error && !rollback_error &&
				 !memcmp(fixture.sectors[1], first, 512) &&
				 !memcmp(fixture.sectors[2], second, 512), "commit verified sectors");
	} else {
		failed += expect(error == EIO, "report write or verification failure");
		if (fail_restore)
			failed += expect(rollback_error == EIO, "report failed rollback separately");
		else
			failed += expect(!rollback_error && !fixture.sectors[1][0] &&
					 !fixture.sectors[2][0] && !fixture.sectors[2][511],
					 "restore both completed and partially written sectors");
	}
	partmgr_transaction_destroy(transaction);
	return failed;
}

static int test_stale(void)
{
	struct fixture fixture = {0};
	struct partmgr_transaction *transaction;
	uint8_t sector[512] = {1};
	int failed, rollback_error;

	transaction = partmgr_transaction_create(512, read_sector, write_sector,
						 sync_disk, &fixture);
	if (!transaction)
		return expect(0, "create stale transaction");
	failed = expect(!partmgr_transaction_set(transaction, 1, sector), "stage stale sector");
	fixture.sectors[1][0] = 0x22;
	failed += expect(partmgr_transaction_commit(transaction, &rollback_error) == ESTALE &&
			 !fixture.writes && fixture.sectors[1][0] == 0x22,
			 "reject external changes before writing");
	partmgr_transaction_destroy(transaction);
	return failed;
}

static int test_replace_and_discard(void)
{
	struct fixture fixture = {0};
	struct partmgr_transaction *transaction;
	uint8_t first[512] = {1}, second[512] = {2};
	int failed = 0, rollback_error;

	transaction = partmgr_transaction_create(512, read_sector, write_sector,
						 sync_disk, &fixture);
	if (!transaction)
		return expect(0, "create replace transaction");
	failed += expect(!partmgr_transaction_set(transaction, 1, first) &&
			 !partmgr_transaction_set(transaction, 1, second) && !fixture.writes,
			 "stage a replacement without writing");
	failed += expect(!partmgr_transaction_commit(transaction, &rollback_error) &&
			 fixture.sectors[1][0] == 2, "commit the latest staged value");
	partmgr_transaction_destroy(transaction);
	fixture.writes = 0;
	transaction = partmgr_transaction_create(512, read_sector, write_sector,
						 sync_disk, &fixture);
	if (!transaction)
		return failed + expect(0, "create discard transaction");
	failed += expect(!partmgr_transaction_set(transaction, 1, first), "stage discarded change");
	partmgr_transaction_destroy(transaction);
	failed += expect(!fixture.writes && fixture.sectors[1][0] == 2,
			 "discard leaves the disk unchanged");
	return failed;
}

static int test_expected_snapshot(void)
{
	struct fixture fixture = {0};
	struct partmgr_transaction *transaction;
	uint8_t expected[512] = {0}, changed[512] = {1};
	int failed, rollback_error;

	transaction = partmgr_transaction_create(512, read_sector, write_sector,
						 sync_disk, &fixture);
	if (!transaction)
		return expect(0, "create checked transaction");
	fixture.sectors[1][0] = 3;
	failed = expect(partmgr_transaction_set_checked(transaction, 1, expected, changed) == ESTALE,
			"reject a sector changed while preparing its replacement");
	expected[0] = 3;
	failed += expect(!partmgr_transaction_set_checked(transaction, 1, expected, changed),
			 "stage against an identical sector snapshot");
	expected[0] = 4;
	failed += expect(partmgr_transaction_set_checked(transaction, 1, expected, changed) == ESTALE,
			 "reject replacement with a different original snapshot");
	failed += expect(!partmgr_transaction_commit(transaction, &rollback_error) &&
			 fixture.sectors[1][0] == 1, "commit the checked transaction");
	partmgr_transaction_destroy(transaction);
	return failed;
}

static int test_read_only_snapshot(void)
{
	struct fixture fixture = {0};
	struct partmgr_transaction *transaction;
	uint8_t original[512] = {0}, changed[512] = {1};
	int failed = 0, rollback_error;

	transaction = partmgr_transaction_create(512, read_sector, write_sector,
						 sync_disk, &fixture);
	if (!transaction)
		return expect(0, "create snapshot transaction");
	failed += expect(!partmgr_transaction_watch(transaction, 1, original) &&
			 !partmgr_transaction_set(transaction, 2, changed),
			 "watch an unchanged old table sector");
	fixture.sectors[1][0] = 3;
	failed += expect(partmgr_transaction_commit(transaction, &rollback_error) == ESTALE &&
			 !fixture.writes && !fixture.sectors[2][0],
			 "reject changes to a watched sector before any write");
	partmgr_transaction_destroy(transaction);
	fixture.sectors[1][0] = 0;
	transaction = partmgr_transaction_create(512, read_sector, write_sector,
						 sync_disk, &fixture);
	if (!transaction)
		return failed + expect(0, "create second snapshot transaction");
	failed += expect(!partmgr_transaction_watch(transaction, 1, original) &&
			 !partmgr_transaction_set(transaction, 2, changed) &&
			 !partmgr_transaction_commit(transaction, &rollback_error) &&
			 fixture.writes == 1 && fixture.sectors[2][0] == 1,
			 "verify watched sectors without writing them");
	partmgr_transaction_destroy(transaction);
	fixture.writes = 0;
	fixture.sectors[2][0] = 0;
	transaction = partmgr_transaction_create(512, read_sector, write_sector,
						 sync_disk, &fixture);
	if (!transaction)
		return failed + expect(0, "create watch-to-write transaction");
	failed += expect(!partmgr_transaction_watch(transaction, 1, original) &&
			 !partmgr_transaction_set_checked(transaction, 1, original, changed) &&
			 !partmgr_transaction_watch(transaction, 1, original) &&
			 !partmgr_transaction_commit(transaction, &rollback_error) &&
			 fixture.writes == 1 && fixture.sectors[1][0] == 1,
			 "upgrade a watched sector to a write without losing its update");
	partmgr_transaction_destroy(transaction);
	fixture.writes = 0;
	fixture.fail_write = 2;
	fixture.sectors[1][0] = 0;
	transaction = partmgr_transaction_create(512, read_sector, write_sector,
						 sync_disk, &fixture);
	if (!transaction)
		return failed + expect(0, "create snapshot rollback transaction");
	failed += expect(!partmgr_transaction_watch(transaction, 1, original) &&
			 !partmgr_transaction_set(transaction, 2, changed) &&
			 !partmgr_transaction_set(transaction, 3, changed) &&
			 partmgr_transaction_commit(transaction, &rollback_error) == EIO &&
			 !rollback_error && !fixture.sectors[1][0] &&
			 !fixture.sectors[2][0] && !fixture.sectors[3][0] && fixture.writes == 4,
			 "restore written sectors without writing watched sectors");
	partmgr_transaction_destroy(transaction);
	return failed;
}

static int test_revert(void)
{
	struct fixture fixture = {0};
	struct partmgr_transaction *transaction;
	uint8_t first[512] = {1}, second[512] = {2}, watched[512] = {0};
	int failed = 0, rollback_error = 0;

	transaction = partmgr_transaction_create(512, read_sector, write_sector,
						 sync_disk, &fixture);
	if (!transaction)
		return expect(0, "create revert transaction");
	failed += expect(!partmgr_transaction_set(transaction, 1, first) &&
			 !partmgr_transaction_watch(transaction, 3, watched) &&
			 !partmgr_transaction_set(transaction, 2, second) &&
			 !partmgr_transaction_commit(transaction, &rollback_error),
			 "commit before revert");
	fixture.sectors[3][0] = 9;
	unsigned int writes = fixture.writes;
	failed += expect(partmgr_transaction_revert(transaction, &rollback_error) == ESTALE &&
			 fixture.writes == writes && fixture.sectors[1][0] == 1 &&
			 fixture.sectors[2][0] == 2, "refuse to revert a stale snapshot");
	fixture.sectors[3][0] = 0;
	fixture.sectors[1][0] = 7;
	failed += expect(partmgr_transaction_revert(transaction, &rollback_error) == ESTALE &&
			 fixture.writes == writes && fixture.sectors[2][0] == 2,
			 "refuse to overwrite a modified committed sector");
	fixture.sectors[1][0] = 1;
	fixture.fail_write = fixture.writes + 2;
	failed += expect(partmgr_transaction_revert(transaction, &rollback_error) == EIO &&
			 !rollback_error && fixture.sectors[1][0] == 1 &&
			 fixture.sectors[2][0] == 2 && !fixture.sectors[3][0] &&
			 fixture.write_lbas[2] == 2 && fixture.write_lbas[3] == 1 &&
			 fixture.write_lbas[4] == 1 && fixture.write_lbas[5] == 2,
			 "roll forward after a partial revert failure");
	fixture.fail_write = 0;
	failed += expect(!partmgr_transaction_revert(transaction, &rollback_error) &&
			 !rollback_error && !fixture.sectors[1][0] &&
			 !fixture.sectors[2][0] && !fixture.sectors[3][0],
			 "restore the original sectors after commit");
	failed += expect(!partmgr_transaction_commit(transaction, &rollback_error) &&
			 !rollback_error && fixture.sectors[1][0] == 1 &&
			 fixture.sectors[2][0] == 2 && !fixture.sectors[3][0],
			 "reapply the same transaction after a verified revert");
	partmgr_transaction_destroy(transaction);
	memset(&fixture, 0, sizeof(fixture));
	transaction = partmgr_transaction_create(512, read_sector, write_sector,
						 sync_disk, &fixture);
	if (!transaction)
		return failed + expect(0, "create readback failure transaction");
	failed += expect(!partmgr_transaction_set(transaction, 1, first) &&
			 !partmgr_transaction_set(transaction, 2, second) &&
			 !partmgr_transaction_commit(transaction, &rollback_error),
			 "commit before revert readback failure");
	fixture.corrupt_write = fixture.writes + 1;
	failed += expect(partmgr_transaction_revert(transaction, &rollback_error) == EIO &&
			 !rollback_error && fixture.sectors[1][0] == 1 && fixture.sectors[2][0] == 2,
			 "roll forward after a corrupt revert readback");
	partmgr_transaction_destroy(transaction);
	memset(&fixture, 0, sizeof(fixture));
	transaction = partmgr_transaction_create(512, read_sector, write_sector,
						 sync_disk, &fixture);
	if (!transaction)
		return failed + expect(0, "create failed roll-forward transaction");
	failed += expect(!partmgr_transaction_set(transaction, 1, first) &&
			 !partmgr_transaction_set(transaction, 2, second) &&
			 !partmgr_transaction_commit(transaction, &rollback_error),
			 "commit before failed roll-forward");
	fixture.fail_write = fixture.writes + 2;
	fixture.fail_restore = 1;
	failed += expect(partmgr_transaction_revert(transaction, &rollback_error) == EIO &&
			 rollback_error == EIO &&
			 partmgr_transaction_revert(transaction, NULL) == EINVAL,
			 "report a failed roll-forward and refuse another revert");
	partmgr_transaction_destroy(transaction);
	return failed;
}

int main(void)
{
	int failed = test_transaction(0, 0, 0) + test_transaction(2, 0, 0) +
		     test_transaction(0, 2, 0) + test_transaction(2, 0, 1) + test_stale() +
		     test_replace_and_discard() + test_expected_snapshot() + test_read_only_snapshot() +
		     test_revert();

	if (!failed)
		puts("transaction fixture tests passed");
	return failed != 0;
}
