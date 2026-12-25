target-user-backup-selftest += $(O)/user/backup-test/main.c.o
target-user-backup-selftest += $(O)/user/backup-test/vectors.S.o
$(O)/user/backup-test/vectors.S.o: \
	$(TOPDIR)/user/backup-test/vectors/empty-settings.auxback \
	$(TOPDIR)/user/backup-test/vectors/app.auxback
target-user-backup-selftest += $(O)/user/libbackup.so
target-user-backup-selftest += $(O)/libs/mbedtls/builtin.a
target-flags-user-backup-test-main.c.o += $(mbedtls-user-flags)
$(O)/user/backup-selftest.elf: $(target-user-backup-selftest)
target-user-backup-selftest-image := $(O)/user/backup-selftest.stripped.elf
$(target-user-backup-selftest-image): $(O)/user/backup-selftest.elf
	@echo "  STRIP   $$(realpath --relative-to=$(O) $@)"
	@$(STRIP) -o $@ $<

backup-selftest: $(O)/user/backup-selftest.elf
.PHONY: backup-selftest
