import sys
import gc
fired = False
def bad(e):
    global fired
    fired = True
def finish(e):
    assert not fired
    sys.call("print", "script memory: canceled unpublished timer")
def probe():
    full = False
    failed = False
    filler = [None] * 200000
    try:
        for i in range(len(filler)):
            filler[i] = object()
    except MemoryError:
        full = True
    try:
        sys.call("timer", 0, bad)
    except MemoryError:
        failed = True
    filler = None
    gc.collect()
    assert full and failed
probe()
sys.call("timer", 50, finish)
