# libbcdedit, the Boot Configuration Data model over hivex.

target-libs-libbcdedit := $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(sort $(wildcard $(TOPDIR)/user/libbcdedit/*.c)))

target-flags-user-libbcdedit += \
	-fPIC \
	-DUSER \
	-I$(TOPDIR)/user/libbcdedit \
	-I$(TOPDIR)/libs/hivex/include \
	-Wno-unused-parameter

target-flags-user-libbcdedit.so += \
	-Wl,-soname,libbcdedit.so \
	-Wl,--hash-style=sysv

$(O)/user/libbcdedit.so: $(target-libs-libbcdedit) $(O)/user/libhivex.so $(O)/user/libc.so
target-user += $(O)/user/libbcdedit.stripped.so

default-incs += -I$(TOPDIR)/user/libbcdedit
