package cn.classfun.auxos.launcher.root;

import cn.classfun.auxos.launcher.root.ILogSink;

// libauxkexec-load in the root service process. Results are its exit codes:
// 0 ok, 1 failed, 2 usage.
interface ILoader {
    String version();

    // Load a kexec module with its symbols bound to /proc/kallsyms.
    int insmod(String module, String params, ILogSink sink);

    // Plan, stream and arm; the module places everything (auto placement).
    // initramfs and tree may be null; outTree gets the edited tree.
    int load(String image, String initramfs, String tree, String cmdline,
             String outTree, boolean fullMem, boolean dryRun, ILogSink sink);

    int disarm(ILogSink sink);
}
