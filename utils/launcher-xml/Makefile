$(O)/utils/launcher-xml/selftest: $(TOPDIR)/utils/launcher-xml/selftest.c \
	$(TOPDIR)/user/desktop-shell/launcher-apps.c \
	$(wildcard $(TOPDIR)/libs/mxml/mxml-*.c)
	@mkdir -p $(@D)
	$(HOSTCC) -D_GNU_SOURCE -DUSER -std=gnu11 -O1 -g -fno-builtin \
		-ffunction-sections -fdata-sections -Wl,--gc-sections \
		-fsanitize=address -fno-omit-frame-pointer -include stddef.h -include dirent.h \
		-I$(TOPDIR)/libs/mxml -I$(TOPDIR)/user/desktop-shell \
		-idirafter $(TOPDIR)/include/stdc \
		-Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
		-Wl,--wrap=read,--wrap=open,--wrap=close,--wrap=malloc,--wrap=realloc \
		$^ -o $@

launcher-xml-selftest: $(O)/utils/launcher-xml/selftest
	$<
.PHONY: launcher-xml-selftest
