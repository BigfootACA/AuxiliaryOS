TOPDIR := $(CURDIR)
ifndef O
$(error Set O to the session's build directory)
endif

NATIVE_CC ?= cc
NATIVE_FLAGS := -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror
PARTMGR_TESTS := $(TOPDIR)/user/libpartmgr/tests
PARTMGR_SOURCE := $(TOPDIR)/user/libpartmgr

$(O)/partmgr-mbr-test: $(PARTMGR_TESTS)/mbr.c $(PARTMGR_SOURCE)/mbr.c $(PARTMGR_SOURCE)/mbr.h
	$(NATIVE_CC) $(NATIVE_FLAGS) $(filter %.c,$^) -o $@

$(O)/partmgr-mbr-file: $(PARTMGR_TESTS)/mbr-file.c $(PARTMGR_SOURCE)/mbr.c $(PARTMGR_SOURCE)/mbr.h
	$(NATIVE_CC) $(NATIVE_FLAGS) $(filter %.c,$^) -o $@

$(O)/partmgr-mbr-edit-test: $(PARTMGR_TESTS)/mbr-edit.c $(PARTMGR_SOURCE)/mbr.c $(PARTMGR_SOURCE)/mbr-edit-impl.c $(PARTMGR_SOURCE)/mbr.h
	$(NATIVE_CC) $(NATIVE_FLAGS) $(filter %.c,$^) -o $@

$(O)/partmgr-mbr-new-test: $(PARTMGR_TESTS)/mbr-new.c $(PARTMGR_SOURCE)/mbr.c $(PARTMGR_SOURCE)/mbr-edit-impl.c $(PARTMGR_SOURCE)/mbr-create-impl.c $(PARTMGR_SOURCE)/mbr.h
	$(NATIVE_CC) $(NATIVE_FLAGS) $(filter %.c,$^) -o $@

$(O)/partmgr-transaction-test: $(PARTMGR_TESTS)/transaction.c $(PARTMGR_SOURCE)/transaction-impl.c $(PARTMGR_SOURCE)/transaction.h
	$(NATIVE_CC) $(NATIVE_FLAGS) $(filter %.c,$^) -o $@

$(O)/partmgr-mbr-write-test: $(PARTMGR_TESTS)/mbr-write.c $(PARTMGR_SOURCE)/mbr.c $(PARTMGR_SOURCE)/mbr-edit-impl.c $(PARTMGR_SOURCE)/mbr-create-impl.c $(PARTMGR_SOURCE)/mbr-write-impl.c $(PARTMGR_SOURCE)/mbr-snapshot-impl.c $(PARTMGR_SOURCE)/transaction-impl.c
	$(NATIVE_CC) $(NATIVE_FLAGS) $(filter %.c,$^) -o $@

$(O)/partmgr-mbr-write-4096-test: $(PARTMGR_TESTS)/mbr-write-4096.c $(PARTMGR_SOURCE)/mbr.c $(PARTMGR_SOURCE)/mbr-edit-impl.c $(PARTMGR_SOURCE)/mbr-create-impl.c $(PARTMGR_SOURCE)/mbr-write-impl.c $(PARTMGR_SOURCE)/mbr-snapshot-impl.c $(PARTMGR_SOURCE)/transaction-impl.c
	$(NATIVE_CC) $(NATIVE_FLAGS) $(filter %.c,$^) -o $@

.PHONY: test
test: $(O)/partmgr-mbr-test $(O)/partmgr-mbr-file $(O)/partmgr-mbr-edit-test $(O)/partmgr-mbr-new-test $(O)/partmgr-transaction-test $(O)/partmgr-mbr-write-test $(O)/partmgr-mbr-write-4096-test
	$(O)/partmgr-mbr-test
	$(O)/partmgr-mbr-edit-test
	$(O)/partmgr-mbr-new-test
	$(O)/partmgr-transaction-test
	$(O)/partmgr-mbr-write-4096-test
	python3 $(PARTMGR_TESTS)/mbr-sfdisk.py $(O)/partmgr-mbr-file $(O)
	python3 $(PARTMGR_TESTS)/mbr-write-sfdisk.py $(O)/partmgr-mbr-write-test $(O)
