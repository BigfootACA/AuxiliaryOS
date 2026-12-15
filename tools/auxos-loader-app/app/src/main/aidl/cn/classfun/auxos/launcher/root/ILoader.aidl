// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher.root;

import cn.classfun.auxos.launcher.root.ILogSink;

// libauxkexec-load in the root service process. Results are its exit codes:
// 0 ok, 1 failed, 2 usage.
interface ILoader {
    String version();

    // Load a kexec module with its symbols bound to /proc/kallsyms.
    int insmod(String module, String params, ILogSink sink);

    // Plan, stream and arm; the module places everything (auto placement).
    // The tree is always the running kernel's. initramfs may be null;
    // adbKeys null hands AuxOS no host keys; outTree gets the edited tree.
    int load(String image, String imageSha256, String initramfs, String initramfsSha256,
             String adbKeys, String cmdline, String outTree, boolean fullMem,
             boolean dryRun, ILogSink sink);

    int disarm(ILogSink sink);
}
