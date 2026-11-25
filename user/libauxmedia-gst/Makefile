target-user-libauxmedia-gst += $(O)/user/libauxmedia-gst/plugin.c.o
target-user-libauxmedia-gst += $(O)/user/libauxmedia-gst/source.c.o
target-user-libauxmedia-gst += $(O)/user/libauxmedia-gst/sink.c.o
$(O)/user/libauxmedia-gst.so: $(target-user-libauxmedia-gst) $(O)/user/libauxmedia.so $(O)/user/libc.so
target-flags-user-libauxmedia-gst.so += -Wl,-soname,libauxmedia-gst.so
target-user += $(O)/user/libauxmedia-gst.stripped.so

target-user-auxmedia-gst-selftest += $(O)/user/libauxmedia-gst/selftest.c.o
target-user-auxmedia-gst-selftest += $(O)/user/libauxmedia-gst.so
target-user-auxmedia-gst-selftest += $(O)/user/libauxmedia.so
$(O)/user/auxmedia-gst-selftest.elf: $(target-user-auxmedia-gst-selftest)
target-user += $(O)/user/auxmedia-gst-selftest.stripped.elf
auxmedia-gst-selftest: $(O)/user/auxmedia-gst-selftest.elf
.PHONY: auxmedia-gst-selftest
