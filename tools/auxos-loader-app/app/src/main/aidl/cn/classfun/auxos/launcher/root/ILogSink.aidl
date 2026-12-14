// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher.root;

// One loader message: level 0 progress, 1 error.
oneway interface ILogSink {
    void line(int level, String msg);
}
