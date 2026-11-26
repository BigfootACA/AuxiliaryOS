// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "usb-uas-qemu-test"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<linux/usbdevice_fs.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/scsi.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>
#include<kernel/usb/usb.h>
#include"../../drivers/storage/scsi/usb-uas/uas-test.h"

#define UAS_TARGET_SERIAL "AUX-UAS-TARGET"
#define UAS_MULTI_LUN_SERIAL "AUX-UAS-MULTI-LUN"
#define UAS_TARGET_SECTORS (32U * 1024U * 1024U / BLOCK_SECTOR_SIZE)
#define UAS_READ_BYTES (4U * 1024U)
#define UAS_CLEANUP_TIMEOUT 5000U

static char uas_fault_mode[16];

REGISTER_CMDLINE(uas_qemu_fault){
	.key="uas_qemu_fault=",.type=cmd_cb_str,
	.target.ptr=uas_fault_mode,.val_len=sizeof(uas_fault_mode),
};

struct uas_io_state {
	gendisk *disk;
	bool stop;
	unsigned int reads;
	int error;
	completion done;
};

struct uas_race_state {
	completion ready;
	completion released;
	completion cancel_seen;
	bool started;
	bool canceling;
	bool cancel_done;
	int result;
};

struct uas_event_state {
	const char *event;
	bool seen;
	bool cancel_seen;
	bool detach_seen;
	bool disarm_seen;
	bool gate_done_seen;
	bool gate_lock_taken;
	completion entered;
	completion release;
	completion unregister_started;
	completion unregister_done;
	bool blocking;
};

struct uas_action_state {
	completion done;
};

struct uas_lifetime {
	unsigned refs;
	struct uas_io_state state;
	struct uas_race_state race;
	struct uas_event_state events;
	struct uas_action_state action;
	int unregister_result;
	int replacement_result;
};

static void uas_lifetime_put(struct uas_lifetime *lifetime);

static void uas_event_hook(void *arg, const char *event, usb_urb *urb)
{
	struct uas_event_state *state = arg;

	(void)urb;
	if (state->blocking) {
		complete(&state->entered);
		wait_for_completion(&state->release);
	}
	if (!state->event)
		state->event = event;
	if (!strcmp(event, "usb_test_cancel"))
		state->cancel_seen = true;
	else if (!strcmp(event, "usb_test_detach"))
		state->detach_seen = true;
	else if (!strcmp(event, "usb_test_disarm"))
		state->disarm_seen = true;
	else if (!strcmp(event, "usb_test_gate_done"))
		state->gate_done_seen = true;
	__atomic_store_n(&state->seen, true, __ATOMIC_RELEASE);
}

static int uas_hook_unregister_worker(void *arg)
{
	struct uas_lifetime *lifetime = arg;
	struct uas_event_state *state = &lifetime->events;

	complete(&state->unregister_started);
	lifetime->unregister_result = usb_test_event_unregister(uas_event_hook);
	complete(&state->unregister_done);
	uas_lifetime_put(lifetime);
	return 0;
}

static int uas_action_worker(void *arg)
{
	struct uas_lifetime *lifetime = arg;
	struct uas_action_state *action = &lifetime->action;

	usb_test_gate_release(ETIMEDOUT);
	complete(&action->done);
	uas_lifetime_put(lifetime);
	return 0;
}

static void uas_lifetime_get(struct uas_lifetime *lifetime)
{
	__atomic_add_fetch(&lifetime->refs, 1, __ATOMIC_RELAXED);
}

static void uas_lifetime_put(struct uas_lifetime *lifetime)
{
	if (__atomic_sub_fetch(&lifetime->refs, 1, __ATOMIC_ACQ_REL) == 0)
		free(lifetime);
}

static task *uas_create_thread(struct uas_lifetime *lifetime,
		const char *name, runnable_t *entry)
{
	task *thread;

	uas_lifetime_get(lifetime);
	thread = task_create_kernel_ex(name, entry, lifetime,
		TASK_PRIORITY_DEFAULT, false);
	if (!thread)
		uas_lifetime_put(lifetime);
	return thread;
}

static bool uas_thread_finished(task *thread);

static unsigned int passed, failed;

static void check(bool ok, const char *what)
{
	if (ok)
		passed++, log_debug("pass: %s", what);
	else
		failed++, log_error("FAIL: %s", what);
}

static bool uas_record(const blk_disk_record *record)
{
	return !strcmp(record->identity.bus, "scsi") &&
		record->identity.scsi_valid &&
		(!strcmp(record->identity.serial, UAS_TARGET_SERIAL) ||
		 !strcmp(record->identity.serial, "AUX-UAS-OTHER") ||
		 !strcmp(record->identity.serial, UAS_MULTI_LUN_SERIAL) ||
		 !strcmp(record->identity.serial, "AUX-UAS-UNSET"));
}

static unsigned int uas_count(void)
{
	blk_disk_record *records = malloc(64 * sizeof(*records));
	size_t written = 0, total = 0, count = 0;

	if (!records)
		return 0;
	if (blk_registry_snapshot(records, 64, &written, &total)) {
		free(records);
		return 0;
	}
	for (size_t i = 0; i < written; i++)
		if (uas_record(&records[i]))
			count++;
	free(records);
	return (unsigned int)count;
}

static bool wait_uas_count(unsigned int count, unsigned int milliseconds)
{
	for (unsigned int elapsed = 0; elapsed <= milliseconds; elapsed += 50) {
		if (uas_count() == count)
			return true;
		task_msleep(50);
	}
	return false;
}

static bool uas_target_record(blk_disk_record *target)
{
	blk_disk_record *records = malloc(64 * sizeof(*records));
	size_t written = 0, total = 0;
	bool found = false;

	if (!records)
		return false;
	if (blk_registry_snapshot(records, 64, &written, &total)) {
		free(records);
		return false;
	}
	for (size_t i = 0; i < written; i++)
		if (uas_record(&records[i]) &&
		    (records[i].capacity == UAS_TARGET_SECTORS ||
		     !strcmp(records[i].identity.serial, UAS_TARGET_SERIAL)) &&
		    records[i].identity.scsi_target == 0 &&
		    records[i].identity.scsi_lun == 0) {
			*target = records[i];
			found = true;
			break;
		}
	free(records);
	return found;
}

static bool uas_multi_lun_record(blk_disk_record *target)
{
	blk_disk_record *records = malloc(64 * sizeof(*records));
	size_t written = 0, total = 0;
	bool found = false;

	if (!records)
		return false;
	if (blk_registry_snapshot(records, 64, &written, &total)) {
		free(records);
		return false;
	}
	for (size_t i = 0; i < written; i++)
		if (uas_record(&records[i]) &&
		    !strcmp(records[i].identity.serial, UAS_MULTI_LUN_SERIAL) &&
		    records[i].identity.scsi_target == 0 &&
		    records[i].identity.scsi_lun > 0) {
			*target = records[i];
			found = true;
			break;
		}
	free(records);
	return found;
}

static int uas_reader(void *data)
{
	struct uas_lifetime *lifetime = data;
	struct uas_io_state *state = &lifetime->state;
	uint8_t *buffer = malloc(UAS_READ_BYTES);

	if (!buffer) {
		__atomic_store_n(&state->error, ENOMEM, __ATOMIC_RELEASE);
		blk_disk_put(state->disk);
		complete(&state->done);
		uas_lifetime_put(lifetime);
		return 0;
	}
	while (!__atomic_load_n(&state->stop, __ATOMIC_ACQUIRE)) {
		int r = blk_read(state->disk, 0, buffer, UAS_READ_BYTES);

		if (!r)
			__atomic_add_fetch(&state->reads, 1, __ATOMIC_RELEASE);
		else {
			__atomic_store_n(&state->error, r, __ATOMIC_RELEASE);
			break;
		}
		task_msleep(1);
	}
	free(buffer);
	blk_disk_put(state->disk);
	complete(&state->done);
	uas_lifetime_put(lifetime);
	return 0;
}

static bool uas_wait_thread(task *thread, unsigned int timeout);

static bool uas_wait_reader(task **thread, struct uas_io_state *state,
			    int *code, uint64_t timeout)
{
	int joined = 0;
	bool finished;

	if (!*thread)
		return true;
	finished = !wait_for_completion_timeout(&state->done, timeout);
	if (!finished || !uas_wait_thread(*thread, UAS_CLEANUP_TIMEOUT))
		return false;
	joined = task_join(*thread, code);
	*thread = NULL;
	return !joined && !*code;
}

static bool uas_join_reader_any(task **thread, struct uas_io_state *state,
			       int *code, uint64_t timeout)
{
	if (!*thread)
		return true;
	if (wait_for_completion_timeout(&state->done, timeout) ||
	    !uas_wait_thread(*thread, UAS_CLEANUP_TIMEOUT))
		return false;
	if (task_join(*thread, code))
		return false;
	*thread = NULL;
	return true;
}

static bool uas_thread_finished(task *thread)
{
	bool finished;

	if (!thread)
		return true;
	sched_lock_acquire();
	finished = thread->state == TASK_ZOMBIE && !thread->oncpu;
	sched_lock_release();
	return finished;
}


static bool uas_wait_thread(task *thread, unsigned int timeout)
{
	uint64_t deadline = timer_read_milliseconds() + timeout;

	while (!uas_thread_finished(thread)) {
		if (timeout && timer_read_milliseconds() >= deadline)
			return false;
		task_msleep(1);
	}
	return true;
}

static bool uas_stop_thread(task **thread)
{
	bool finished;

	if (!*thread)
		return true;
	finished = uas_wait_thread(*thread, UAS_CLEANUP_TIMEOUT);
	if (finished) {
		int code = 0;
		(void)task_join(*thread, &code);
		*thread = NULL;
		return true;
	}
	if (task_detach(*thread))
		log_error("UAS worker remains live after detach");
	*thread = NULL;
	return false;
}

static bool uas_start_thread(task *thread, const char *what)
{
	int error = task_start(thread);

	check(!error, what);
	return !error;
}

static bool uas_watchdog_join(task **thread, completion *done, int *code,
			      unsigned int timeout, const char *what)
{
	bool timely, finished;

	if (!*thread) {
		check(false, what);
		return false;
	}
	timely = !wait_for_completion_timeout(done, timeout);
	finished = uas_wait_thread(*thread, UAS_CLEANUP_TIMEOUT);

	if (!timely) {
		log_error("UAS worker watchdog state=%u oncpu=%p",
			  (*thread)->state, (*thread)->oncpu);
		check(false, what);
	}
	if (!finished) {
		check(false, "stop a live UAS worker before releasing its context");
		finished = uas_stop_thread(thread);
		return false;
	}
	(void)task_join(*thread, code);
	*thread = NULL;
	return timely;
}

static int uas_cancel_worker(void *arg)
{
	struct uas_lifetime *lifetime = arg;
	struct uas_race_state *race = &lifetime->race;

	__atomic_store_n(&race->started, true, __ATOMIC_RELEASE);
	complete(&race->ready);
	__atomic_store_n(&race->canceling, true, __ATOMIC_RELEASE);
	complete(&race->released);
	race->result = usb_test_gate_cancel();
	log_info("UAS race worker cancel result=%d", race->result);
	__atomic_store_n(&race->cancel_done, true, __ATOMIC_RELEASE);
	complete(&race->cancel_seen);
	uas_lifetime_put(lifetime);
	return 0;
}

static sector_t uas_test_sector(gendisk *disk)
{
	return disk->capacity - disk->logical_block_size / BLOCK_SECTOR_SIZE;
}

static void uas_pattern(uint8_t *buffer, uint8_t seed)
{
	for (size_t i = 0; i < BLOCK_SECTOR_SIZE; i++)
		buffer[i] = (uint8_t)(i ^ seed);
}

static bool uas_write_pattern(gendisk *disk, uint8_t seed)
{
	uint8_t write[BLOCK_SECTOR_SIZE];
	sector_t sector = uas_test_sector(disk);

	uas_pattern(write, seed);
	int write_error = blk_write(disk, sector, write, sizeof(write));
	int flush_error = write_error ? EIO : blk_flush(disk);

	log_info("UAS write sector=%llu capacity=%llu block=%u write=%d"
		" flush=%d", sector, disk->capacity, disk->logical_block_size,
		write_error, flush_error);
	return !write_error && !flush_error;
}

static bool uas_verify_pattern(gendisk *disk, uint8_t seed)
{
	uint8_t expected[BLOCK_SECTOR_SIZE], read[BLOCK_SECTOR_SIZE];
	sector_t sector = uas_test_sector(disk);

	uas_pattern(expected, seed);
	int read_error = blk_read(disk, sector, read, sizeof(read));
	int flush_error = read_error ? EIO : blk_flush(disk);
	bool match = !read_error && !memcmp(expected, read, sizeof(read));

	log_info("UAS verify sector=%llu capacity=%llu block=%u read=%d"
		" flush=%d match=%d", sector, disk->capacity,
		disk->logical_block_size, read_error, flush_error, match);
	return !read_error && !flush_error && match;
}

static bool uas_io(gendisk *disk, uint8_t seed)
{
	return uas_write_pattern(disk, seed) && uas_verify_pattern(disk, seed);
}

static int uas_usbfs_reset(usb_device*device){
	file*fo=NULL;
	char path[64];
	intn_t result=0;
	int r;
	if(!device||!device->bus)return ENODEV;
	if(snprintf(path,sizeof(path),"/dev/bus/usb/%03d/%03u",
		device->bus->busnum,device->address)<=0)return EINVAL;
	r=file_open(NULL,&fo,path,FILE_RW);
	if(!r)r=file_ioctl(fo,USBDEVFS_RESET,0,NULL,&result);
	if(fo)file_unref(fo);
	return r;
}

static bool uas_check_command_condition(gendisk *disk)
{
	scsi_device *present = disk ? disk->private : NULL;
	uint8_t cdb[6] = { 0xff };

	if (!present)
		return false;
	return scsi_execute(present, cdb, sizeof(cdb), SCSI_DATA_NONE, NULL, 0,
					 NULL) == EIO;
}

static int usb_uas_qemu_selftest(void)
{
	struct uas_lifetime *lifetime = calloc(1, sizeof(*lifetime));
	struct uas_io_state *state;
	struct uas_race_state *race;
	struct uas_event_state *events;
	struct uas_action_state *action;
	blk_disk_record *before = NULL, *after = NULL, *multi = NULL;
	const char *fault = uas_fault_mode;
	bool fault_early = !strcmp(fault, "early");
	bool fault_error = !strcmp(fault, "error");
	bool fault_malformed = !strcmp(fault, "malformed");
	bool fault_target = !strcmp(fault, "target");
	bool fault_release = !strcmp(fault, "release");
	bool fault_cancel = !strcmp(fault, "cancel");
	bool fault_timeout = !strcmp(fault, "timeout");
	bool fault_timeout_cancel = !strcmp(fault, "timeout-cancel");
	bool fault_disarm_cancel = !strcmp(fault, "disarm-cancel");
	bool fault_detach_cancel = !strcmp(fault, "detach-cancel");
	bool fault_reset = !strcmp(fault, "reset");
	bool fault_status_timeout = !strcmp(fault, "status-timeout");
	bool fault_hotremove_io = !strcmp(fault, "hotremove-io");
	bool fault_hotremove_tmf = !strcmp(fault, "hotremove-tmf");
	bool fault_wrap = !strcmp(fault, "wrap");
	bool announced = false, reader_started = false;
	usb_device *target_device = NULL;
	task *reader = NULL;
	gendisk *disk = NULL;
	uint8_t target_endpoint = 0;
	uint64_t id = 0;
	int reader_error = 0, gate_result = 0;
	int reader_result = 0;
	int worker_result = 0;
	bool reader_finished, event_registered = false;
	bool event_drained = true;
	task *worker = NULL;
	task *hook_worker = NULL;
	task *action_worker = NULL;
	unsigned int gate_timeout = fault_timeout ? 1000U : 15000U;

	if (!lifetime)
		return ENOMEM;
	lifetime->refs = 1;
	state = &lifetime->state;
	race = &lifetime->race;
	events = &lifetime->events;
	action = &lifetime->action;
	passed = failed = 0;
	completion_init(&state->done, "uas-reader-done");
	completion_init(&race->ready, "uas-race-ready");
	completion_init(&race->released, "uas-race-released");
	completion_init(&race->cancel_seen, "uas-race-cancel-seen");
	completion_init(&events->entered, "uas-hook-entered");
	completion_init(&events->release, "uas-hook-release");
	completion_init(&events->unregister_started, "uas-hook-unregister-started");
	completion_init(&events->unregister_done, "uas-hook-unregister-done");
	completion_init(&action->done, "uas-action-done");
	log_info("=== USB UAS QEMU lifecycle start ===");
	if (strcmp(fault, "default") &&
	    *fault && !fault_early && !fault_error && !fault_target &&
	    !fault_release && !fault_cancel && !fault_timeout &&
	    !fault_timeout_cancel && !fault_disarm_cancel &&
	    !fault_detach_cancel && !fault_reset && !fault_status_timeout &&
	    !fault_hotremove_io && !fault_hotremove_tmf && !fault_malformed && !fault_wrap) {
		check(false, "recognize the requested UAS fault injection");
		goto out;
	}
	event_registered = !usb_test_event_register(uas_event_hook, events);
	check(event_registered, "register the UAS test event hook");
	if (*fault)
		log_info("UAS fault injection: %s", fault);
	before = calloc(1, sizeof(*before));
	after = calloc(1, sizeof(*after));
	multi = calloc(1, sizeof(*multi));
	check(before && after && multi, "allocate UAS target records");
	if (!before || !after || !multi)
		goto out;
	check(wait_uas_count(3, 30000),
	      "QEMU enumerates two UAS devices including a multi-LUN target");
	if (uas_count() != 3)
		goto out;
	check(uas_target_record(before), "resolve the removable UAS target");
	if (!before->id)
		goto out;
	check(uas_multi_lun_record(multi) && multi->identity.scsi_lun > 0,
	      "resolve the UAS multi-LUN target at LUN greater than zero");
	if (!multi->id)
		goto out;
	check(before->capacity == UAS_TARGET_SECTORS &&
	      before->logical_block_size == BLOCK_SECTOR_SIZE,
	      "the removable UAS target has the expected geometry");
	id = fault_error || fault_hotremove_tmf ? multi->id : before->id;
	check((disk = blk_disk_get_by_id(id)) != NULL,
	      fault_error ? "pin the multi-LUN UAS target" :
	      "pin the enumerated UAS target");
	if (!disk)
		goto out;
	if (fault_status_timeout)
		usb_uas_test_status_delay(disk, false);
	check(uas_io(disk, 0x5a), "UAS target read, write and flush preserve data");
	if (fault_error) {
		check(usb_uas_test_ready_iu(disk, false),
		      "inject a nonterminal READ_READY status");
		check(uas_io(disk, 0x5a),
		      "READ_READY does not complete or recycle the command tag");
		check(usb_uas_test_ready_iu_nonterminal(disk),
		      "READ_READY stays nonterminal until final status");
		check(usb_uas_test_ready_iu(disk, true),
		      "inject a nonterminal WRITE_READY status");
		check(uas_io(disk, 0x5a),
		      "WRITE_READY does not complete or recycle the command tag");
		check(usb_uas_test_ready_iu_nonterminal(disk),
		      "WRITE_READY stays nonterminal until final status");
	}
	check(uas_check_command_condition(disk),
	      "a valid CHECK CONDITION from an invalid command returns EIO");
	check(uas_io(disk, 0x5a),
	      "the UAS tag remains usable after a CHECK CONDITION");
	if (fault_malformed) {
		check(usb_uas_test_malformed_status(disk, true),
		      "inject a short terminal status IU");
		check(!uas_io(disk, 0x5a),
		      "a malformed terminal status fails the command");
		check(usb_uas_test_malformed_recovered(disk),
		      "a malformed terminal status quarantines and drains its tag");
		check(uas_io(disk, 0x5a),
		      "I/O continues after malformed status recovery");
		log_info("UAS malformed complete");
		announced = true;
		goto out;
	}
	state->disk = blk_disk_get_by_id(id);
	check(state->disk != NULL, "pin the UAS target for in-flight I/O");
	if (state->disk) {
		reader = uas_create_thread(lifetime, "uas-io", uas_reader);
		check(reader != NULL, "create the in-flight UAS reader");
		if (reader) {
			check(!usb_uas_test_target(disk, &target_device,
						   &target_endpoint),
			      "resolve the target USB device and data endpoint");
			if (!failed)
				check(!usb_test_gate_arm(target_device,
					fault_target ? task_current() : reader,
					USB_TRANSFER_BULK, target_endpoint, true,
						UAS_READ_BYTES, gate_timeout),
				      "arm the HCD gate for the target reader");
			if (!failed && !task_start(reader)) {
				reader_started = true;
				check(true, "start in-flight UAS target reads");
			} else if (!failed) {
				check(false, "start in-flight UAS target reads");
			}
		}
	}
	if (!reader_started)
		goto out;
	check(usb_test_gate_wait_entered(10000),
	      "the target request is held before the TRB publish");
	if (failed)
		goto out;
	check(usb_test_gate_staged(),
	      "the gated TRB is still software-owned before publish");
	if (failed)
		goto out;
	if (!fault_timeout && !fault_timeout_cancel)
		check(usb_test_gate_arm(target_device, reader, USB_TRANSFER_BULK,
					target_endpoint, true, UAS_READ_BYTES,
					gate_timeout) == EBUSY,
		      "a held gate refuses a second arm until its reader exits");
	if (fault_reset) {
		check(uas_usbfs_reset(target_device) == EBUSY,
		      "production USBDEVFS reset is refused while UAS has active URBs");
		check(!usb_uas_test_reset_completion_cleanup(disk) &&
		      usb_uas_test_reset_lock_safe(disk),
		      "reset completion does not take host lock while reader is in flight");
		__atomic_store_n(&state->stop, true, __ATOMIC_RELEASE);
		usb_test_gate_release(0);
		reader_finished = uas_wait_reader(&reader, state, &reader_result,
						  3000);
		check(reader_finished, "reset-bound UAS reader finishes");
		if (!reader_finished)
			goto out;
		check(uas_usbfs_reset(target_device) == 0,
		      "production USBDEVFS reset rebuilds UAS streams after tags drain");
		check(uas_io(disk, 0x5a),
		      "UAS I/O continues after stream reset");
		log_info("UAS reset complete");
		announced = true;
		goto out;
	}
	if (fault_status_timeout) {
		usb_uas_test_status_delay(disk, true);
		usb_test_gate_release(0);
		reader_finished = uas_join_reader_any(&reader, state, &reader_result,
						       15000);
		check(reader_finished, "status-timeout reader finishes");
		check(__atomic_load_n(&state->error, __ATOMIC_ACQUIRE) == ETIMEDOUT,
		      "status timeout preserves the original error");
		check(usb_uas_test_status_timeout_seen(disk),
		      "status-timeout exercised a real HCD timeout");
		if (!reader_finished)
			goto out;
		usb_uas_test_status_delay(disk, false);
		check(uas_io(disk, 0x5a),
		      "new commands do not consume the delayed old status");
		log_info("UAS status-timeout complete");
		announced = true;
		goto out;
	}
	if (fault_timeout) {
		__atomic_store_n(&state->stop, true, __ATOMIC_RELEASE);
		reader_finished = uas_wait_reader(&reader, state, &reader_result,
						  15000);
		check(reader_finished, "the timed-out target read finishes");
		if (!reader_finished)
			goto out;
		check(__atomic_load_n(&state->error, __ATOMIC_ACQUIRE) == ETIMEDOUT,
		      "the timeout path fails the target command");
		check(usb_test_gate_result() == ETIMEDOUT,
		      "the timeout path records ETIMEDOUT without publishing");
		check(uas_io(disk, 0x5a),
		      "the same endpoint ring remains usable after timeout rollback");
		log_info("UAS timeout complete");
		announced = true;
		goto out;
	}
	if (fault_timeout_cancel) {
		__atomic_store_n(&state->stop, true, __ATOMIC_RELEASE);
		usb_test_gate_cancel_hold();
		worker = uas_create_thread(lifetime, "uas-race-cancel",
					   uas_cancel_worker);
		check(worker != NULL,
		      "create the timeout/cancel overlap worker");
		if (!worker)
			goto out;
		if (!uas_start_thread(worker,
				      "start the timeout/cancel overlap worker")) {
			uas_lifetime_put(lifetime);
			task_free(worker);
			worker = NULL;
			goto out;
		}
		check(usb_test_gate_cancel_started(1000),
		      "timeout/cancel worker reaches the live URB");
		usb_test_gate_release(ETIMEDOUT);
		usb_test_gate_cancel_release();
		if (!uas_watchdog_join(&worker, &race->cancel_seen, &worker_result,
				       10000, "timeout/cancel worker completes"))
			goto out;
		check(uas_wait_reader(&reader, state, &reader_result, 15000),
		      "the timed-out/cancelled target read finishes");
		if (failed)
			goto out;
		check(usb_test_gate_result() == ECANCELED ||
		      usb_test_gate_result() == ETIMEDOUT,
		      "timeout/cancel settles to one final failure state");
		check(race->result == 0 && events->cancel_seen,
		      "timeout/cancel reaches the live URB");
		check(uas_io(disk, 0x5a),
		      "the endpoint ring remains usable after timeout/cancel");
		log_info("UAS timeout-cancel complete");
		announced = true;
		goto out;
	}
	if (fault_disarm_cancel) {
		__atomic_store_n(&state->stop, true, __ATOMIC_RELEASE);
		usb_test_gate_cancel_hold();
		worker = uas_create_thread(lifetime, "uas-race-cancel",
					   uas_cancel_worker);
		check(worker != NULL, "create the disarm/cancel overlap worker");
		if (!worker)
			goto out;
		if (!uas_start_thread(worker,
				      "start the disarm/cancel overlap worker")) {
			uas_lifetime_put(lifetime);
			task_free(worker);
			worker = NULL;
			goto out;
		}
		check(usb_test_gate_cancel_started(1000),
		      "disarm/cancel worker reaches the live URB");
		usb_test_gate_disarm();
		usb_test_gate_cancel_release();
		check(events->disarm_seen, "disarm/cancel observed the disarm callback");
		if (!uas_watchdog_join(&worker, &race->cancel_seen, &worker_result,
				       10000, "disarm/cancel worker completes"))
			goto out;
		check(race->result == 0 && events->cancel_seen,
		      "disarm/cancel reaches the live URB");
		check(uas_wait_reader(&reader, state, &reader_result, 15000),
		      "the disarmed/cancelled target read finishes");
		check(usb_test_gate_disarmed(),
		      "disarm drains the active reader before rearm");
		check(uas_io(disk, 0x5a),
		      "the endpoint ring remains usable after disarm/cancel");
		log_info("UAS disarm-cancel complete");
		announced = true;
		goto out;
	}
	if (fault_release) {
		__atomic_store_n(&state->stop, true, __ATOMIC_RELEASE);
		usb_test_gate_release(0);
		reader_finished = uas_wait_reader(&reader, state, &reader_result,
						  3000);
		check(reader_finished, "the released target read finishes");
		if (!reader_finished)
			goto out;
		check(__atomic_load_n(&state->reads, __ATOMIC_ACQUIRE) > 0,
		      "releasing the gate publishes and completes the target read");
	}
	if (fault_cancel) {
		__atomic_store_n(&state->stop, true, __ATOMIC_RELEASE);
		worker_result = usb_test_gate_cancel();
		check(!worker_result,
		      "cancel the gated target request before publish");
		reader_finished = uas_wait_reader(&reader, state, &reader_result,
						  15000);
		check(reader_finished, "the cancelled target read finishes");
		if (!reader_finished)
			goto out;
		check(__atomic_load_n(&state->error, __ATOMIC_ACQUIRE) == ECANCELED ||
		      __atomic_load_n(&state->error, __ATOMIC_ACQUIRE) == ETIMEDOUT,
		      "the cancelled data request fails its command");
		check((usb_test_gate_result() == ECANCELED ||
		       usb_test_gate_result() == ETIMEDOUT),
		      "a pre-publish cancel reports cancellation or timeout");
		check(uas_io(disk, 0x5a),
		      "the same endpoint ring remains usable after rollback");
	}
	if (fault_early) {
		usb_test_gate_release(0);
		task_msleep(10);
	}
	if (fault_error) {
		usb_uas_test_late_status(disk, true);
		usb_test_gate_release(EIO);
		check(usb_uas_test_late_status_wait_entered(disk, 5000),
		      "error recovery waits for the original status drain");
		check(usb_uas_test_quarantine_held(disk),
		      "late status keeps the failed tag quarantined");
		usb_uas_test_late_status_release(disk);
		reader_finished = uas_join_reader_any(&reader, state, &reader_result,
						  15000);
		check(reader_finished &&
		      __atomic_load_n(&state->error, __ATOMIC_ACQUIRE) == EIO,
		      "the injected data error completes the reader");
		if (!reader_finished)
			goto out;
		check(usb_uas_test_tmf_isolated(disk),
		      "the abort task management tag is isolated");
		check(usb_uas_test_tmf_lun(disk, multi->identity.scsi_lun),
		      "the abort task management IU uses the command LUN");
		check(usb_uas_test_late_status_recovered(disk),
		      "late command status is drained before quarantine release");
		check(uas_io(disk, 0x5a),
		      "UAS I/O continues after task management recovery");
		log_info("UAS error complete");
		announced = true;
		goto out;
	}
	if (fault_wrap) {
		__atomic_store_n(&state->stop, true, __ATOMIC_RELEASE);
		usb_test_gate_release(0);
		reader_finished = uas_join_reader_any(&reader, state, &reader_result,
						  15000);
		check(reader_finished, "the tag-wrap reader drains before quarantine seed");
		if (!reader_finished)
			goto out;
		check(usb_uas_test_tag_wrap_setup(disk),
		      "seed a quarantined high tag at the stream boundary");
		for (unsigned i = 0; i < 64; i++)
			check(uas_io(disk, (uint8_t)i),
			      "UAS tags wrap without leaving the stream range");
		log_info("UAS tag-wrap complete");
		announced = true;
		goto out;
	}
	if (fault_hotremove_tmf) {
		check(usb_uas_test_tmf_hold(disk, true),
		      "hold the abort task management transaction");
		usb_test_gate_release(EIO);
		check(usb_uas_test_tmf_wait_entered(disk, 5000),
		      "reader enters TMF while still holding the host lock");
		log_info("UAS hotremove-tmf remove");
		usb_test_cancel_device_urbs(target_device);
		for (unsigned i = 0; i < 1500 && !events->detach_seen; i++)
			task_msleep(10);
		check(events->detach_seen,
		      "hot removal cancels URBs while TMF is in flight");
		usb_uas_test_tmf_release(disk);
		reader_finished = uas_join_reader_any(&reader, state, &reader_result,
						       15000);
		check(reader_finished, "TMF and hot removal reader finishes");
		if (disk) {
			blk_disk_put(disk);
			disk = NULL;
		}
		check(wait_uas_count(1, 15000),
		      "TMF hot removal unpublishes the removable UAS device");
		log_info("UAS hotremove removed");
		check(wait_uas_count(3, 60000),
		      "TMF hot insertion restores the multi-LUN baseline");
		log_info("UAS hotremove inserted");
		log_info("UAS hotremove-tmf complete");
		announced = true;
		goto out;
	}
	if (fault_detach_cancel) {
		__atomic_store_n(&state->stop, true, __ATOMIC_RELEASE);
		usb_test_gate_cancel_hold();
		worker = uas_create_thread(lifetime, "uas-race-cancel",
					   uas_cancel_worker);
		check(worker != NULL, "create the detach/cancel overlap worker");
		if (!worker)
			goto out;
		if (!uas_start_thread(worker,
				      "start the detach/cancel overlap worker")) {
			uas_lifetime_put(lifetime);
			task_free(worker);
			worker = NULL;
			goto out;
		}
		check(usb_test_gate_cancel_started(1000),
		      "detach/cancel worker reaches the live URB");
		events->blocking = true;
		action_worker = uas_create_thread(lifetime, "uas-gate-action",
					    uas_action_worker);
		check(action_worker != NULL, "create the blocking gate action worker");
		if (!action_worker || !uas_start_thread(action_worker,
				      "start the blocking gate action worker")) {
			if (action_worker)
				uas_lifetime_put(lifetime);
			task_free(action_worker);
			action_worker = NULL;
			goto out;
		}
		check(!wait_for_completion_timeout(&events->entered, 1000),
		      "gate action enters the blocking test callback");
		hook_worker = uas_create_thread(lifetime, "uas-hook-unregister",
					  uas_hook_unregister_worker);
		check(hook_worker != NULL,
		      "create the hook unregister drain worker");
		if (hook_worker &&
		    !uas_start_thread(hook_worker,
				      "start the hook unregister drain worker")) {
			uas_lifetime_put(lifetime);
			task_free(hook_worker);
			hook_worker = NULL;
			goto out;
		}
		check(hook_worker && !wait_for_completion_timeout(&events->unregister_started, 1000),
		      "hook unregister starts while gate action is in flight");
		if (!uas_watchdog_join(&hook_worker, &events->unregister_done,
					&worker_result, 10000,
					"hook unregister keeps callbacks closed on timeout"))
			goto out;
		check(lifetime->unregister_result == ETIMEDOUT,
		      "hook unregister reports its drain timeout");
		lifetime->replacement_result =
			usb_test_event_register(uas_event_hook, events);
		check(lifetime->replacement_result == EBUSY,
		      "replacement event hook is refused while callbacks drain");
		check(!usb_test_event_idle(),
		      "event unregister remains closed until callbacks finish");
		complete(&events->release);
		check(usb_test_event_wait_unregistered(UAS_CLEANUP_TIMEOUT),
		      "hook unregister finishes after the callback");
		if (!uas_watchdog_join(&action_worker, &action->done,
					&worker_result, UAS_CLEANUP_TIMEOUT,
					"gate action worker completes"))
			goto out;
		events->blocking = false;
		events->detach_seen = false;
		events->cancel_seen = false;
		events->gate_lock_taken = false;
		check(!(lifetime->replacement_result =
			usb_test_event_register(uas_event_hook, events)),
		      "event hook can be registered after its callback drains");
		if (lifetime->replacement_result)
			goto out;
		event_registered = true;
		usb_test_cancel_device_urbs(target_device);
		usb_test_gate_cancel_release();
		if (!uas_watchdog_join(&worker, &race->cancel_seen, &worker_result,
				       10000, "detach/cancel worker completes"))
			goto out;
		check(uas_wait_reader(&reader, state, &reader_result, 15000),
		      "the detached/cancelled target read finishes");
		check(race->result == 0 && events->cancel_seen,
		      "detach/cancel reaches the live URB");
		check(events->detach_seen, "detach/cancel observed the detach callback");
		check(events->gate_lock_taken,
		      "event callbacks can take the gate lock");
		check(uas_io(disk, 0x5a),
		      "the endpoint ring remains usable after detach/cancel");
		log_info("UAS detach-cancel complete");
		announced = true;
		goto out;
	}
	if (fault_hotremove_io) {
		/* Keep the reader in its live data URB while QEMU disconnects it. */
		announced = true;
		blk_disk_put(disk);
		disk = NULL;
		log_info("UAS hotremove remove");
		check(wait_uas_count(1, 15000),
		      "in-flight QEMU hot removal unpublishes one LUN");
		check(!uas_target_record(after),
		      "in-flight QEMU hot removal removes the selected target");
		log_info("UAS hotremove removed");
		check(wait_uas_count(3, 60000),
		      "in-flight QEMU hot insertion restores the LUN");
		log_info("UAS hotremove inserted");
		__atomic_store_n(&state->stop, true, __ATOMIC_RELEASE);
		usb_test_gate_disarm();
		usb_test_gate_cancel_release();
		reader_finished = uas_wait_thread(reader, 20000);
		check(reader_finished, "in-flight hot-remove reader exits after cancellation");
		if (reader_finished) {
			check(!task_join(reader, &reader_result),
			      "join the in-flight hot-remove reader");
			reader = NULL;
		}
		check(uas_target_record(after),
		      "resolve the reinserted target after in-flight removal");
		log_info("UAS hotremove complete");
		goto out;
	}
	announced = true;
	log_info("UAS hotremove ready");
	if (disk) {
		blk_disk_put(disk);
		disk = NULL;
	}
	__atomic_store_n(&state->stop, true, __ATOMIC_RELEASE);
	usb_test_gate_release(0);
	usb_test_gate_disarm();
	reader_finished = uas_wait_reader(&reader, state, &reader_result, 20000);
	check(reader_finished, "stop the held reader before device removal");
	if (!reader_finished) {
		log_info("UAS hotremove abort");
		goto out;
	}
	log_info("UAS hotremove remove");
	check(wait_uas_count(1, 15000), "QEMU hot removal unpublishes one UAS device");
	check(!uas_target_record(after),
	      "QEMU hot removal removes the selected target");
	log_info("UAS hotremove removed");
	check(wait_uas_count(3, 60000), "QEMU hot insertion restores the LUN");
	log_info("UAS hotremove inserted");
	log_info("UAS hotremove complete");
	if (reader) {
		reader_finished = uas_wait_reader(&reader, state, &reader_result,
						  5000);
	}
	reader_error = __atomic_load_n(&state->error, __ATOMIC_ACQUIRE);
	reader_error = reader_result ? reader_result : reader_error;
	gate_result = usb_test_gate_result();
	log_info("UAS held request result reader=%d gate=%d",
		reader_error, gate_result);
	if (fault_release) {
		check(!reader_error && gate_result == 0,
		      "the released gate completed through the normal publish path");
	} else if (fault_cancel) {
		check(!reader_finished || gate_result == ECANCELED ||
		      gate_result == ETIMEDOUT,
		      "the cancelled gate stayed unpublished and completed no data");
	} else {
		check(reader_finished && !gate_result,
		      "the hot-remove reader completes before device removal");
	}
	check(uas_target_record(after), "resolve the reinserted UAS target");
	if (after->id) {
		check(!strcmp(after->identity.serial, before->identity.serial) &&
		      after->capacity == before->capacity &&
		      after->logical_block_size == before->logical_block_size,
		      "the reinserted UAS target retains its identity and geometry");
		id = after->id;
		check((disk = blk_disk_get_by_id(id)) != NULL,
		      "pin the reinserted UAS target");
	}
	check(disk && uas_verify_pattern(disk, 0x5a),
	      "the reinserted UAS target preserves the pre-removal data");
	check(disk && uas_io(disk, 0xa5),
	      "the reinserted UAS target still reads, writes and flushes");
	check(uas_count() == 3, "QEMU lifecycle returns to its baseline LUN count");
out:
	if (!announced)
		log_info("UAS hotremove abort");
	__atomic_store_n(&state->stop, true, __ATOMIC_RELEASE);
	usb_test_gate_disarm();
	usb_test_gate_cancel_release();
	events->blocking = false;
	complete(&events->release);
	if (event_registered) {
		int unregister_result = usb_test_event_unregister_all();

		check(!unregister_result,
		      "unregister the UAS test event hook");
		event_drained = usb_test_event_wait_unregistered(UAS_CLEANUP_TIMEOUT);
		check(event_drained,
		      "drain the UAS test event hook callbacks");
	}
	if (worker) {
		if (!uas_stop_thread(&worker))
			check(false, "the UAS race worker exits before cleanup");
		worker = NULL;
	}
	if (hook_worker) {
		if (!uas_stop_thread(&hook_worker))
			check(false, "the UAS hook worker exits before cleanup");
		hook_worker = NULL;
	}
	if (action_worker) {
		if (!uas_stop_thread(&action_worker))
			check(false, "the UAS action worker exits before cleanup");
		action_worker = NULL;
	}
	if (reader) {
		if (reader_started) {
			if (uas_wait_thread(reader, UAS_CLEANUP_TIMEOUT))
				check(!task_join(reader, &reader_result),
				      "join the bounded UAS reader");
			else {
				check(false, "the UAS reader exits before cleanup");
				if (!uas_stop_thread(&reader))
					check(false, "the UAS reader context stays live");
			}
		} else {
			task_free(reader);
			uas_lifetime_put(lifetime);
		}
		reader = NULL;
	}
	if (!reader_started && state->disk) {
		blk_disk_put(state->disk);
		state->disk = NULL;
	}
	if (disk)
		blk_disk_put(disk);
	free(after);
	free(before);
	free(multi);
	if (event_drained)
		uas_lifetime_put(lifetime);
	else
		log_error("retain UAS lifecycle context until event callbacks drain");
	log_info("USB UAS QEMU lifecycle: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(usb_uas_qemu, "uas-qemu",
	"USB UAS QEMU lifecycle self test", usb_uas_qemu_selftest, SELFTEST_EXPLICIT);
