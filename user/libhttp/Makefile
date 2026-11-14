# A bounded HTTP/1.1 client for the userland services that need one.
target-user-libhttp += $(O)/user/libhttp/http.c.o
target-flags-user-libhttp += $(mbedtls-user-flags) -fno-lto $(stack-unlimited)
target-flags-user-libhttp-http.c.o += -I$(TOPDIR)/include/stdc

$(O)/user/libhttp.a: $(target-user-libhttp)
target-user += $(O)/user/libhttp.a
