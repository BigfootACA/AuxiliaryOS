# prebuilt/

Build inputs kept out of git. Gradle adds `prebuilt/assets/` to the app's
assets, so the APK carries:

```
prebuilt/assets/
  builtin/kernel.zst                 the built-in AuxOS kernel Image, zstd-compressed
  builtin/version.txt                its version, YYYY.MM.DD.r<12-char SHA> of
                                     the AuxOS commit it was built from
  modules/<kmi>/kexec-into-auxos.ko  the kexec module for one GKI generation,
                                     e.g. modules/android15-6.6/kexec-into-auxos.ko
```

The app unpacks `builtin/kernel.zst` to its own storage on first start (and
again when `version.txt` changes), and picks the module whose `<kmi>` matches
the running kernel (`uname -r` 6.6.56-android15-8-... gives android15-6.6).

Without `builtin/`, the app still builds; it then boots only imported kernels.

To make them:

```sh
zstd -19 --long=27 -o prebuilt/assets/builtin/kernel.zst /path/to/AuxOS/kernel.kern
git -C /path/to/AuxOS log -1 --date=format:%Y.%m.%d --abbrev=12 --format=%cd.r%h \
	> prebuilt/assets/builtin/version.txt
tools/kexec-into-auxos/build-gki.sh /tmp/kia android15-6.6
cp /tmp/kia/kexec-into-auxos.ko prebuilt/assets/modules/android15-6.6/
```
