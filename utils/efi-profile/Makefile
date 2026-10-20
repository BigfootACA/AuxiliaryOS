$(O)/utils/efi-profile/elf-profile.c.o: $(TOPDIR)/utils/efi-profile/elf-profile.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -flto=8 -fPIC -fvisibility=hidden -Wall -Wextra -Werror \
		$(shell pkg-config --cflags glib-2.0) -c $< -o $@

$(O)/utils/efi-profile/elf-profile.so: $(O)/utils/efi-profile/elf-profile.c.o
	$(HOSTCC) -shared -flto=8 $< -o $@

$(O)/utils/efi-profile/register-profile.c.o: $(TOPDIR)/utils/efi-profile/register-profile.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -flto=8 -fPIC -fvisibility=hidden -Wall -Wextra -Werror \
		$(shell pkg-config --cflags glib-2.0) -c $< -o $@

$(O)/utils/efi-profile/register-profile.so: $(O)/utils/efi-profile/register-profile.c.o
	$(HOSTCC) -shared -flto=8 $< -o $@

$(O)/utils/efi-profile/exit-profile.c.o: $(TOPDIR)/utils/efi-profile/exit-profile.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -flto=8 -fPIC -fvisibility=hidden -Wall -Wextra -Werror \
		$(shell pkg-config --cflags glib-2.0) -c $< -o $@

$(O)/utils/efi-profile/exit-profile.so: $(O)/utils/efi-profile/exit-profile.c.o
	$(HOSTCC) -shared -flto=8 $< -o $@
