# SPDX-License-Identifier: LGPL-3.0-or-later
# Build the freestanding ARM64 Win32 ACPI proof helper when a Windows SDK is
# available.  The guest never receives a helper from a different build.

O ?= build-acpiwin
CLANG ?= clang
LLD_LINK ?= lld-link
DLLTOOL ?= llvm-dlltool
KERNEL32_LIB ?= $(O)/kernel32.lib
TARGET := $(O)/acpi-win.exe
OBJECT := $(O)/acpi-win.obj

.PHONY: all clean validate-probe import-lib

all: $(TARGET)

$(O):
	mkdir -p $@

$(OBJECT): acpi-win.c | $(O)
	$(CLANG) --target=aarch64-pc-windows-msvc -ffreestanding -fshort-wchar \
		-fno-builtin -fno-stack-protector -fno-exceptions -O2 -c $< -o $@

$(TARGET): $(OBJECT) $(KERNEL32_LIB)
	$(LLD_LINK) /machine:arm64 /subsystem:console /entry:main /nodefaultlib \
		/out:$@ $< $(KERNEL32_LIB)

$(O)/kernel32.lib: kernel32.def | $(O)
	$(DLLTOOL) -m arm64 -d $< -l $@

import-lib: $(O)/kernel32.lib

validate-probe: $(TARGET)
	python3 result_disk.py --validate-probe $(TARGET)

clean:
	rm -rf -- $(O)
