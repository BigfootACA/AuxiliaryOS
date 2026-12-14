# AuxOS 启动器

从已 root 的 Android 一键 kexec 进 AuxOS。界面用 Jetpack Compose，root 用 libsu。

## 结构

```
app/                     Android App（Kotlin + Compose）
  kexec/BootRunner.kt    启动流程：检查 → 载入内核模块 → 载入镜像 → 设备树 → 准备跳转 → 跳转
  root/LoaderService.kt  libsu RootService：在 root 进程里调用 libauxkexec-load.jni.so
native/                  auxkexec-load，拆成三部分
  auxkexec-load.c        libauxkexec-load.so      日志、默认选项和 akl_load 的步骤（规划、交给模块）
  adb-keys.c             libauxkexec-load.so      把 Android 的 adb_keys 追加到 initramfs
  regions.c              libauxkexec-load.so      设备树的内存与保留区、动态放置、空洞、借出的缓冲区
  tree.c                 libauxkexec-load.so      给 AuxOS 的设备树：命令行、/chosen、/memory、位图空间
  payload.c              libauxkexec-load.so      读文件、检查 Image 头和各段放置
  akl-internal.h                                  以上各部分共用的结构和声明
  insmod.c               libauxkexec-load.so      按 /proc/kallsyms 绑定符号后载入模块
  jni.c                  libauxkexec-load.jni.so  JNI 包装（App 用）
  cli.c                  auxkexec-load            命令行包装（adb / 主机测试用）
  tests/host-test.sh     主机上的规划测试
prebuilt/                内置 AuxOS 与内核模块（不进 git，见 prebuilt/README.md）
```

内核模块是 `tools/kexec-into-auxos` 的 `kexec-into-auxos.ko`（`build-gki.sh` 每个 KMI 编一次），
native 用那里的 netlink 客户端（`kexec-into-auxos-genl.c`）和接口头文件，libfdt 用 `libs/libfdt`。
跳转走 framework 的重启：`svc power reboot kexec-into-auxos`，和电源菜单的重启一样经过 ShutdownThread。

## 构建

App（Linux 主机，Android SDK + NDK 29）：

```sh
./gradlew assembleDebug
```

`./gradlew` 不提交 wrapper jar，按 `gradle/wrapper/gradle-wrapper.properties` 下载并校验
Gradle 9.6.0；需要 `curl` 或 `wget`、`sha256sum` 和 `unzip`。

只编 native 并在 Linux 主机上测试（需要 cmake、dtc、fdtget、python3）：

```sh
native/tests/host-test.sh
```

## 用命令行测试

Gradle 编出来的 `auxkexec-load` 和 `libauxkexec-load.so` 在
`app/build/intermediates/cxx/Debug/*/obj/arm64-v8a/`，一起推到设备上同一个目录即可运行（rpath 是 `$ORIGIN`）：

```sh
adb push auxkexec-load libauxkexec-load.so /data/local/tmp/akl/
adb shell su -c '/data/local/tmp/akl/auxkexec-load -n -a auto -R -c "loglevel=6" /data/local/tmp/kernel'
```

`-n` 只规划不动内核模块。不给 INITRAMFS 参数就是不带 initramfs 启动。
