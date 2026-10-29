target-user-libmime += $(O)/user/libmime/mime.c.o
target-flags-user-libmime-mime.c.o += -I$(TOPDIR)/libs/mxml
target-flags-user-libmime.so += -Wl,-soname,libmime.so

$(O)/user/libmime.so: $(target-user-libmime) $(O)/user/libmxml.so $(O)/user/libc.so
target-user += $(O)/user/libmime.stripped.so
