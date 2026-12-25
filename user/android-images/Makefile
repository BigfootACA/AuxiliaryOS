android-images-dir := $(O)/user/android-images
android-images-lib := $(addprefix $(android-images-dir)/,io.c.o lp-disk.c.o lp-edit.c.o vbmeta.c.o)
android-images-lib += $(O)/user/libinstall/stream.c.o
android-images-lib += $(O)/user/libinstall/partition.c.o
android-images-lib += $(O)/user/libinstall/writer.c.o
target-flags-user-android-images += $(mbedtls-user-flags) -fPIC -I$(TOPDIR)/user/bootctrl
target-flags-user-libandroidimg.so += -Wl,-soname,libandroidimg.so -Wl,--hash-style=sysv
$(O)/user/libandroidimg.so: $(android-images-lib) $(O)/user/libbootctrl.so \
	$(O)/libs/mbedtls/builtin.a $(O)/user/libc.so
$(O)/user/android-images.elf: $(android-images-dir)/main.c.o $(O)/user/libandroidimg.so
target-user += $(O)/user/libandroidimg.stripped.so $(O)/user/android-images.stripped.elf

target-user-android-images-selftest += $(android-images-dir)/tests/rollback-selftest.c.o
target-user-android-images-selftest += $(android-images-dir)/tests/vbmeta-fixture.S.o
$(android-images-dir)/tests/vbmeta-fixture.S.o: \
	$(TOPDIR)/user/android-images/tests/vbmeta-original.bin \
	$(TOPDIR)/user/android-images/tests/vbmeta-lower.bin \
	$(TOPDIR)/user/android-images/tests/vbmeta-tag1.bin \
	$(TOPDIR)/user/android-images/tests/vbmeta-tag1-key.bin
$(O)/user/android-images-selftest.elf: $(target-user-android-images-selftest) $(O)/user/libandroidimg.so
target-user += $(O)/user/android-images-selftest.stripped.elf
android-images-selftest: $(O)/user/android-images-selftest.elf
.PHONY: android-images-selftest

target-user-android-images-fixtures-test += \
	$(android-images-dir)/tests/guest-fixtures.c.o
$(O)/user/android-images-fixtures-test.elf: \
		$(target-user-android-images-fixtures-test)
target-user += $(O)/user/android-images-fixtures-test.stripped.elf
