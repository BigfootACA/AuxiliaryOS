import sys
import gc
call = sys.call
assert str(call("echo", -0.0)) == "-0.0"
assert str(call("echo", {"items":[-0.0]})["items"][0]) == "-0.0"
def fails(fn):
    failed = False
    try:
        fn()
    except Exception:
        failed = True
    assert failed
tree = call("echo", {"items":[True,None,-42,1.25,"hello"],"empty":{}})
assert tree["items"][0] == True and tree["items"][1] == None and tree["items"][2] == -42
assert tree["items"][3] == 1.25 and tree["items"][4] == "hello"
assert call("echo", 9223372036854775807) == 9223372036854775807
fails(lambda: call("echo", 9223372036854775808))
cycle = {}
cycle["self"] = cycle
fails(lambda: call("echo", cycle))
fails(lambda: call("missing"))
fails(lambda: call("timer", -1, lambda e: None))
fails(lambda: call("file.open", "bad\0path", "w"))
fails(lambda: call("file.open", "/no/such/path", "r"))
data = call("buffer", "a\0b")
assert call("echo", bytes([255,0,128])) == bytes([255,0,128])
assert call("text", data) == "a\0b"
file = call("file.open", "/tmp/script-data", "w")
assert call("file.write", file, data) == 3
call("close", file)
call("close", file)
fails(lambda: call("file.read", file, 1))
file = call("file.open", "/tmp/script-data", "r")
assert call("text", call("file.read", file, 8)) == "a\0b"
assert call("text", call("file.read", file, 8)) == ""
call("close", file)
partmgr = call("partmgr.open", "/tmp/script-data")
fails(lambda: call("partmgr.gpt.load", partmgr))
fails(lambda: call("partmgr.open", "/tmp/script-data"))
call("close", partmgr)
disk = call("file.open", "/tmp/script-partmgr", "w")
call("file.write", disk, call("buffer", "\0" * 262144))
call("close", disk)
mgr = call("partmgr.open", "/tmp/script-partmgr")
call("partmgr.gpt.create", mgr, "10000000-0000-0000-0000-000000000001")
call("partmgr.gpt.alignment", mgr, 4096)
call("partmgr.gpt.new", mgr, 0, {"first_lba": 64, "last_lba": 127, "name": "data",
    "type_guid": "c12a7328-f81f-11d2-ba4b-00a0c93ec93b",
    "unique_guid": "10000000-0000-0000-0000-000000000003"})
entries = call("partmgr.list", mgr)
assert len(entries) == 1 and entries[0]["type_guid"] == "c12a7328-f81f-11d2-ba4b-00a0c93ec93b" and \
    entries[0]["unique_guid"] == "10000000-0000-0000-0000-000000000003"
call("partmgr.gpt.set-type", mgr, 0, "10000000-0000-0000-0000-000000000002")
assert call("partmgr.commit", mgr)["committed"]
call("close", mgr)
mgr = call("partmgr.open", "/tmp/script-partmgr")
call("partmgr.gpt.load", mgr)
entries = call("partmgr.list", mgr)
assert len(entries) == 1 and entries[0]["type_guid"] == "10000000-0000-0000-0000-000000000002" and \
    entries[0]["unique_guid"] == "10000000-0000-0000-0000-000000000003"
call("partmgr.gpt.set-name", mgr, 0, "discarded")
call("partmgr.rollback", mgr)
assert call("partmgr.list", mgr)[0]["name"] == "data"
call("close", mgr)
for slot in ("a", "b"):
    path = "/tmp/script-partmgr-target-" + slot
    disk = call("file.open", path, "w")
    call("file.write", disk, call("buffer", "\0" * 262144))
    call("close", disk)
    target = call("partmgr.open", path)
    call("partmgr.gpt.create", target, "10000000-0000-0000-0000-000000000001")
    call("partmgr.gpt.alignment", target, 4096)
    call("partmgr.gpt.new", target, 0, {"first_lba": 64, "last_lba": 127, "name": "boot_" + slot + " ",
        "type_guid": "0fc63daf-8483-4772-8e79-3d69d8477de4",
        "unique_guid": "10000000-0000-0000-0000-000000000003"})
    fails(lambda: call("partmgr.commit", target))
    call("close", target)
process = call("process.spawn", ["/bin/sh","-c","exit 7"])
assert call("process.wait", process) == 7
fails(lambda: call("process.wait", process))
call("conf.set", "/script-test/value", tree)
assert call("conf.get", "/script-test/value")["items"][2] == -42
call("conf.delete", "/script-test/value")
call("log", 6, "script-test", "shared backend")
assert call("bus.call", "/script-test", "Echo", tree)["items"][4] == "hello"
assert str(call("bus.call", "/script-test", "Echo", {"value":[-0.0]})["value"][0]) == "-0.0"
file = call("file.open", "/tmp/script-data", "r")
transferred = call("bus.call", "/script-test", "Echo", {"file":file})["file"]
call("close", file)
assert call("text", call("file.read", transferred, 8)) == "a\0b"
call("close", transferred)
memory = call("shm.create", 3)
assert call("shm.write", memory, data) == 3
shared = call("bus.call", "/script-test", "Echo", memory)
assert call("text", call("shm.read", shared)) == "a\0b"
call("close", shared)
fails(lambda: call("bus.call", "/script-test", "Fail", None))
call("bus.set", "/script-test", "Value", 17)
assert call("bus.get", "/script-test", "Value") == 17
state = [False,False,False,False,False]
def on_event(e):
    if e["type"] == 1:
        assert e["value"] == "event"
        state[0] = True
        call("close", sub)
def on_change(e):
    if e["type"] == 7:
        assert e["value"] == 17
        state[1] = True
        call("close", watch)
def on_reply(e):
    assert e["error"] == 0 and e["status"] == 0 and e["value"]["number"] == 23
    assert call("text", call("shm.read", e["value"]["memory"])) == "a\0b"
    call("close", e["value"]["memory"])
    state[2] = True
sub = call("bus.subscribe", "/script-test", "Changed", on_event)
watch = call("bus.watch", "/script-test", "Value", on_change)
pending = call("bus.call_async", "/script-test", "Echo", {"number":23,"memory":memory}, on_reply)
call("close", memory)
call("bus.call", "/script-test", "Emit", None)
def canceled_callback(e):
    raise Exception("canceled timer")
canceled = call("timer", 0, canceled_callback)
call("close", canceled)
def on_timer(e):
    state[3] = True
def on_finish(e):
    assert state[0] and state[1] and state[2] and state[3] and state[4]
    call("print", "script common: values errors buffers files processes confd log bus async timers OK")
timer = call("timer", 0, on_timer)
def on_orphan(e):
    state[4] = True
call("timer", 0, on_orphan)
finish = call("timer", 100, on_finish)
gc.collect()
