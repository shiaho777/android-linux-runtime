import ctypes as c
import errno
import hashlib
import json
import os
from pathlib import Path
import secrets
import subprocess
import sys
import time

save = sys.argv[1] == "save"
env = dict(PATH="/usr/bin:/bin", HOME="/root", USER="root", DISPLAY=":4", LANG="C.UTF-8",
           NO_AT_BRIDGE="1", GSETTINGS_BACKEND="memory", GIO_USE_VFS="local",
           XDG_RUNTIME_DIR="/run/user/0", GTK_USE_PORTAL="0", QT_QPA_PLATFORM="xcb")
state = Path("/run/editor-session")
log = Path("/run/editors.log")


def start(args, **settings):
    with log.open("ab") as stream:
        return subprocess.Popen(args, env={**env, **settings}, stdin=subprocess.DEVNULL,
                                stdout=stream, stderr=stream, start_new_session=True)


def require(condition, reason):
    if not condition:
        raise RuntimeError(reason + " " + log.read_text(errors="replace")[-1300:])


os.chdir("/root")
for file in ["/usr/bin/mousepad", "/usr/bin/featherpad", "/usr/lib/aarch64-linux-gnu/libc.so.6"]:
    try:
        fd = os.open(file, os.O_WRONLY)
    except OSError as error:
        if error.errno != errno.EROFS:
            raise
    else:
        os.close(fd)
        raise RuntimeError("Writable guest program")
print("READ_ONLY_USR=EROFS", flush=True)
if save:
    Path(env["XDG_RUNTIME_DIR"]).mkdir(mode=0o700, parents=True, exist_ok=True)
    Path("/tmp/.X11-unix").mkdir(mode=0o1777, exist_ok=True)
    if not Path("/etc/machine-id").exists() or not Path("/etc/machine-id").stat().st_size:
        subprocess.run(["/usr/bin/dbus-uuidgen", "--ensure=/etc/machine-id"], check=True)
    server = start(["Xvfb", ":4", "-screen", "0", "1024x768x24", "-nolisten", "tcp",
                    "-noreset", "-extension", "GLX"])
    for _ in range(400):
        require(server.poll() is None, "Xvfb exited")
        if Path("/tmp/.X11-unix/X4").exists():
            break
        time.sleep(.05)

x = c.CDLL("libX11.so.6")
xt = c.CDLL("libXtst.so.6")
ptr, word, integer = c.c_void_p, c.c_ulong, c.c_int


def bind(lib, name, result, *params):
    fun = getattr(lib, name)
    fun.argtypes = params
    fun.restype = result
    return fun


d = bind(x, "XOpenDisplay", ptr, c.c_char_p)(b":4")
require(d, "No display")
root = bind(x, "XDefaultRootWindow", word, ptr)(d)
receiver = bind(x, "XCreateSimpleWindow", word, ptr, word, *([integer]*5), word, word)(d, root, 0, 0, 1, 1, 0, 0, 0)
atom = bind(x, "XInternAtom", word, ptr, c.c_char_p, integer)
read = bind(x, "XGetWindowProperty", integer, ptr, word, word, c.c_long, c.c_long, integer, word, ptr, ptr, ptr, ptr, ptr)
free = bind(x, "XFree", integer, ptr)
tree = bind(x, "XQueryTree", integer, ptr, word, ptr, ptr, ptr, ptr)
focus = bind(x, "XSetInputFocus", integer, ptr, word, integer, word)
raise_window = bind(x, "XRaiseWindow", integer, ptr, word)
code = bind(x, "XKeysymToKeycode", integer, ptr, word)
key = bind(xt, "XTestFakeKeyEvent", integer, ptr, integer, integer, word)
sync = bind(x, "XSync", integer, ptr, integer)
convert = bind(x, "XConvertSelection", integer, ptr, word, word, word, word, word)
owner = bind(x, "XGetSelectionOwner", word, ptr, word)
clip = atom(d, b"CLIPBOARD", 0)
target = atom(d, b"UTF8_STRING", 0)
out = atom(d, b"ALR_COPY", 0)
pid_atom = atom(d, b"_NET_WM_PID", 0)


def prop(window, name):
    data, kind, fmt, n, left = ptr(), word(), integer(), word(), word()
    if read(d, window, name, 0, 128, int(window == receiver), 0, c.byref(kind), c.byref(fmt),
            c.byref(n), c.byref(left), c.byref(data)) or not data:
        return None
    try:
        if fmt.value == 32 and n.value == 1:
            return c.cast(data, c.POINTER(word))[0]
        if fmt.value == 8 and not left.value:
            return c.string_at(data, n.value).decode()
    finally:
        free(data)


def windows():
    values, n, a, b = c.POINTER(word)(), c.c_uint(), word(), word()
    require(tree(d, root, c.byref(a), c.byref(b), c.byref(values), c.byref(n)), "Tree failed")
    found = {}
    try:
        for i in range(n.value):
            ident = values[i]
            attrs = (c.c_long * 48)()
            if not bind(x, "XGetWindowAttributes", integer, ptr, word, ptr)(d, ident, attrs):
                continue
            fields = c.cast(attrs, c.POINTER(integer))
            if fields[2] >= 180 and fields[3] >= 100:
                pid = prop(ident, pid_atom)
                if pid:
                    found[pid] = ident
    finally:
        if values:
            free(values)
    return found


def send(sym, ctrl=False):
    def press(symbol, down):
        require(key(d, code(d, symbol), down, 0), "Input failed")
    if ctrl:
        press(0xffe3, 1)
    press(sym, 1)
    press(sym, 0)
    if ctrl:
        press(0xffe3, 0)
    sync(d, 0)


def text(window, expected):
    send(ord("a"), True)
    send(ord("c"), True)
    for _ in range(45):
        time.sleep(.07)
        if owner(d, clip):
            convert(d, clip, target, out, receiver, 0)
            sync(d, 0)
            time.sleep(.06)
            got = prop(receiver, out)
            if got == expected:
                send(0xff57)
                return
    raise RuntimeError("Clipboard mismatch on window " + str(window))


if save:
    executables = {"mousepad": start(["mousepad", "--disable-server"]),
                   "featherpad": start(["/usr/bin/featherpad"])}
    for _ in range(900):
        found = windows()
        for name, process in executables.items():
            require(process.poll() is None, name + " exited")
        if all(p.pid in found for p in executables.values()):
            break
        time.sleep(.1)
    require(all(p.pid in found for p in executables.values()), "No editor windows " + str(found))
    time.sleep(1)
    records = {k: [p.pid, found[p.pid], secrets.token_hex(8)] for k, p in executables.items()}
else:
    records = json.loads(state.read_text())

boot = hashlib.sha256(Path("/proc/sys/kernel/random/boot_id").read_bytes()).hexdigest()[:16]
for name, (pid, window, value) in records.items():
    proc = Path("/proc") / str(pid)
    require(windows().get(pid) == window and (proc / "comm").read_text().strip() == name, "Identity mismatch")
    maps = (proc / "maps").read_text()
    require("ld-linux-aarch64" in maps and "libc.so.6" in maps and
            ("libgtk-3" if name == "mousepad" else "libQt6") in maps, "Missing dynamic libraries")
    raise_window(d, window)
    focus(d, window, 2, 0)
    sync(d, 0)
    time.sleep(.3)
    if save:
        for char in value:
            send(ord(char))
    text(window, value)
    if not save:
        send(ord("z"))
        text(window, value + "z")
    tasks = sorted(int(p.name) for p in (proc / "task").iterdir())
    require(len(tasks) > 1, "Expected multiple threads")
    print("EDITOR", name, "boot", boot, "pid", pid, "start", (proc / "stat").read_text().split()[21],
          "xid", window, "threads", ",".join(map(str, tasks)), "text", hashlib.sha256(value.encode()).hexdigest()[:16],
          "editable", int(not save), flush=True)
if save:
    state.write_text(json.dumps(records))
