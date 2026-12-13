#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""From the memory scan to the jump nothing may log: dynamic debug can
allocate and a console can start I/O after the bitmap is final. Checks the
scan's functions, full_mem_rewrite()'s success path and the jump sequence.
  tests/no-log-window.py kexec-into-auxos-*.c"""
import re, sys

LOG = re.compile(r"\b(pr_\w+|printk|dev_\w+|dump_stack|WARN\w*)\s*\(")
SCAN = ["full_mem_walk", "full_mem_classify", "full_mem_folio_state", "full_mem_reserved_ours",
        "full_mem_own_mark", "full_mem_own_range", "full_mem_kva_phys", "full_mem_vm_mark",
        "full_mem_write_unusable"]

src = "".join(open(path).read() for path in sys.argv[1:])
bad = []

def body(name):
    m = re.search(r"^(?:static )?[a-z][^\n;]*\b%s\(.*?^}\n" % re.escape(name), src, re.S | re.M)
    return m.group(0) if m else None

for name in SCAN:
    text = body(name)
    if text is None:
        bad.append("no function %s" % name)
    elif LOG.search(text):
        bad.append("%s logs: %s" % (name, LOG.search(text).group(0)))

rewrite = body("full_mem_rewrite")
if rewrite is None:
    bad.append("no function full_mem_rewrite")
else:
    tail = rewrite[rewrite.index("full_mem_write_unusable("):]
    # up to the success return, or the whole rest when success and failure share one return
    success = tail[:tail.index("return 0;")] if "return 0;" in tail else tail
    if LOG.search(success):
        bad.append("full_mem_rewrite logs before its success return: %s" % LOG.search(success).group(0))

at = src.find("full_mem_rewrite())")
end = src.find("jump();", at)
if at < 0 or end < 0:
    bad.append("no jump sequence")
else:
    seq = src[at:end]
    seq = re.sub(r"restart_now\([^)]*\)", "", seq)
    if LOG.search(seq):
        bad.append("the jump sequence logs after the scan: %s" % LOG.search(seq).group(0))

for b in bad:
    print("FAIL:", b)
sys.exit(1 if bad else 0)
