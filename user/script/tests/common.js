const call = sys.call;
function check(ok) { if (!ok) throw new Error("check failed"); }
function fails(fn) { let failed = false; try { fn(); } catch(e) { failed = true; } check(failed); }
check(Object.is(call("echo", -0), -0));
check(Object.is(call("echo", {items: [-0]}).items[0], -0));
const tree = call("echo", {items: [true, sys.null, -42, 1.25, "hello"], empty: {}});
check(tree.items[0] === true && tree.items[1] === null && tree.items[2] === -42);
check(tree.items[3] === 1.25 && tree.items[4] === "hello");
check(call("echo", 9223372036854775807n) === 9223372036854775807n);
fails(() => call("echo", 9223372036854775808n));
const cycle = {}; cycle.self = cycle;
fails(() => call("echo", cycle));
fails(() => call("missing"));
fails(() => call("timer", -1, () => {}));
fails(() => call("file.open", "bad\0path", "w"));
fails(() => call("file.open", "/no/such/path", "r"));
const bytes = call("buffer", "a\0b");
check(new Uint8Array(call("echo", new Uint8Array([255, 0, 128])))[2] === 128);
check(call("text", bytes) === "a\0b");
let file = call("file.open", "/tmp/script-data", "w");
check(call("file.write", file, bytes) === 3);
call("close", file); call("close", file);
fails(() => call("file.read", file, 1));
file = call("file.open", "/tmp/script-data", "r");
check(call("text", call("file.read", file, 8)) === "a\0b");
check(call("text", call("file.read", file, 8)) === "");
call("close", file);
const process = call("process.spawn", ["/bin/sh", "-c", "exit 7"]);
check(call("process.wait", process) === 7);
fails(() => call("process.wait", process));
call("conf.set", "/script-test/value", tree);
check(call("conf.get", "/script-test/value").items[2] === -42);
call("conf.delete", "/script-test/value");
call("log", 6, "script-test", "shared backend");
check(call("bus.call", "/script-test", "Echo", tree).items[4] === "hello");
check(Object.is(call("bus.call", "/script-test", "Echo", {value: [-0]}).value[0], -0));
file = call("file.open", "/tmp/script-data", "r");
const transferred = call("bus.call", "/script-test", "Echo", {file: file}).file;
call("close", file);
check(call("text", call("file.read", transferred, 8)) === "a\0b");
call("close", transferred);
const memory = call("shm.create", 3);
check(call("shm.write", memory, bytes) === 3);
const shared = call("bus.call", "/script-test", "Echo", memory);
check(call("text", call("shm.read", shared)) === "a\0b");
call("close", shared);
fails(() => call("bus.call", "/script-test", "Fail", sys.null));
call("bus.set", "/script-test", "Value", 17);
check(call("bus.get", "/script-test", "Value") === 17);
let received = false, changed = false, replied = false, fired = false, orphan = false;
const sub = call("bus.subscribe", "/script-test", "Changed", e => {
    if (e.type === 1) { check(e.value === "event"); received = true; call("close", sub); }
});
const watch = call("bus.watch", "/script-test", "Value", e => {
    if (e.type === 7) { check(e.value === 17); changed = true; call("close", watch); }
});
const pending = call("bus.call_async", "/script-test", "Echo", {number: 23, memory: memory}, e => {
    check(e.error === 0 && e.status === 0 && e.value.number === 23);
    check(call("text", call("shm.read", e.value.memory)) === "a\0b");
    call("close", e.value.memory); replied = true;
});
call("close", memory);
call("bus.call", "/script-test", "Emit", sys.null);
const canceled = call("timer", 0, () => { throw new Error("canceled timer"); });
call("close", canceled);
const timer = call("timer", 0, () => { fired = true; });
call("timer", 0, () => { orphan = true; });
const finish = call("timer", 100, () => {
    check(received && changed && replied && fired && orphan);
    call("print", "script common: values errors buffers files processes confd log bus async timers OK");
});
