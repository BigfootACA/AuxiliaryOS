import sys
import gc
fired = False
def bad(e):
    global fired
    fired = True
def fail(name, *args):
    args = list(args)
    args.append(bad)
    sys.call("test.wrap_fail")
    failed = False
    try:
        sys.call(name, *args)
    except MemoryError:
        failed = True
    assert failed
fail("timer", 0)
fail("bus.subscribe", "/script-test", "Changed")
fail("bus.watch", "/script-test", "Value")
fail("bus.call_async", "/script-test", "Echo", 23)
assert sys.call("test.wrap_count") == 4
sys.call("bus.call", "/script-test", "Emit", None)
gc.collect()
def finish(e):
    assert not fired
    sys.call("print", "script allocation: canceled unpublished operations")
sys.call("timer", 50, finish)
