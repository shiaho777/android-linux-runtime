import ctypes as c
import mmap
from pathlib import Path
import sys

ptr = c.c_void_p
integer = c.c_int
word = c.c_ulong
x = c.CDLL("libX11.so.6")
xt = c.CDLL("libXtst.so.6")


class Image(c.Structure):
    _fields_ = [(name, integer) for name in ("width", "height", "offset", "format")] + [
        ("data", ptr), ("order", integer), ("unit", integer), ("bit_order", integer), ("pad", integer),
        ("depth", integer), ("stride", integer), ("bpp", integer), ("red", word), ("green", word), ("blue", word)]


def bind(library, name, result, *arguments):
    fun = getattr(library, name)
    fun.restype = result
    fun.argtypes = arguments
    return fun


display = bind(x, "XOpenDisplay", ptr, c.c_char_p)(b":1")
if not display:
    sys.exit(40)
damage = c.CDLL("libXdamage.so.1")
base, error = integer(), integer()
query = bind(damage, "XDamageQueryExtension", integer, ptr, c.POINTER(integer), c.POINTER(integer))
if not query(display, c.byref(base), c.byref(error)):
    sys.exit(41)
root = bind(x, "XDefaultRootWindow", word, ptr)(display)
watch = bind(damage, "XDamageCreate", word, ptr, word, integer)(display, root, 3)
subtract = bind(damage, "XDamageSubtract", None, ptr, word, word, word)
check = bind(x, "XCheckTypedEvent", integer, ptr, integer, ptr)
event = (c.c_long * 24)()
width = bind(x, "XDisplayWidth", integer, ptr, integer)(display, 0)
height = bind(x, "XDisplayHeight", integer, ptr, integer)(display, 0)
get_image = bind(x, "XGetImage", c.POINTER(Image), ptr, word, integer, integer, c.c_uint, c.c_uint, word, integer)
destroy = bind(x, "XDestroyImage", integer, c.POINTER(Image))
motion = bind(xt, "XTestFakeMotionEvent", integer, ptr, integer, integer, integer, word)
button = bind(xt, "XTestFakeButtonEvent", integer, ptr, c.c_uint, integer, word)
key = bind(xt, "XTestFakeKeyEvent", integer, ptr, c.c_uint, integer, word)
keycode = bind(x, "XKeysymToKeycode", c.c_ubyte, ptr, word)
sync = bind(x, "XSync", integer, ptr, integer)
atom = bind(x, "XInternAtom", word, ptr, c.c_char_p, integer)
prop = bind(x, "XGetWindowProperty", integer, ptr, word, word, c.c_long, c.c_long, integer, word,
            c.POINTER(word), c.POINTER(integer), c.POINTER(word), c.POINTER(word), c.POINTER(ptr))
active = atom(display, b"_NET_ACTIVE_WINDOW", 0)
fetch = bind(x, "XFetchName", integer, ptr, word, c.POINTER(c.c_char_p))
free = bind(x, "XFree", integer, ptr)
device = next(p.parent for p in Path("/sys/bus/pci/devices").glob("*/device") if p.read_text().strip() == "0x1110")
with (device / "resource2").open("r+b", buffering=0) as resource:
    plane = mmap.mmap(resource.fileno(), 640 * 480 * 4, flags=mmap.MAP_SHARED)
target = c.addressof(c.c_char.from_buffer(plane))


class ClientMessage(c.Structure):
    _fields_ = [("type", integer), ("serial", word), ("sent", integer), ("display", ptr),
                ("window", word), ("message_type", word), ("format", integer), ("values", c.c_long * 5)]


clients = atom(display, b"_NET_CLIENT_LIST", 0)
get_class = bind(x, "XGetClassHint", integer, ptr, word, ptr)
send_event = bind(x, "XSendEvent", integer, ptr, word, integer, c.c_long, ptr)


def root_windows(key):
    kind, bits, count, remaining, data = word(), integer(), word(), word(), ptr()
    if prop(display, root, key, 0, 4096, 0, 33, c.byref(kind), c.byref(bits),
            c.byref(count), c.byref(remaining), c.byref(data)) or not data.value:
        return []
    try:
        if kind.value != 33 or bits.value != 32:
            return []
        return c.cast(data, c.POINTER(word))[:count.value]
    finally:
        free(data)


query_tree = bind(x, "XQueryTree", integer, ptr, word, ptr, ptr, ptr, ptr)


def root_children():
    root_id, parent, children, count = word(), word(), ptr(), c.c_uint()
    if not query_tree(display, root, c.byref(root_id), c.byref(parent), c.byref(children), c.byref(count)):
        return []
    if not children:
        return []
    try:
        return c.cast(children, c.POINTER(word))[:count.value]
    finally:
        free(children)


def activate(target, close=False):
    for window in reversed(root_children() if close else root_windows(clients)):
        hint = (ptr * 2)()
        if not get_class(display, window, hint):
            continue
        try:
            if not hint[1] or c.string_at(hint[1]).lower() != target:
                continue
        finally:
            for value in hint:
                if value:
                    free(value)
        payload = (c.c_long * 24)()
        message = ClientMessage.from_buffer(payload)
        message.type, message.display, message.window = 33, display, window
        message.format = 32
        if close:
            message.message_type = atom(display, b"WM_PROTOCOLS", 0)
            message.values[0] = atom(display, b"WM_DELETE_WINDOW", 0)
        else:
            message.message_type, message.values[0] = active, 2
        if not send_event(display, window if close else root, 0, 0 if close else (1 << 20) | (1 << 19), payload):
            return "XSendEvent failed"
        sync(display, 0)
        return "OK"
    return "PENDING"


def command(fields, batch=False):
    if fields[0] == "input" and not batch:
        for entry in fields[1:]:
            parts = entry.split(",")
            if parts[0] not in ("pointer", "key"):
                return "Invalid input"
            result = command(parts, True)
            if result != "OK":
                return result
        sync(display, 0)
        return "OK"
    if fields in (["desktop"], ["changed"], ["dirty"]):
        sync(display, 0)
        dirty = fields == ["desktop"]
        while check(display, base.value, event):
            dirty = True
        if not dirty:
            return "IDLE"
        subtract(display, watch, 0, 0)
        if width != 640 or height != 480:
            return f"Unexpected desktop size {width}x{height}"
        if fields == ["dirty"]:
            sync(display, 0)
            return "OK"
        image = get_image(display, root, 0, 0, width, height, -1, 2)
        if not image:
            return "XGetImage failed"
        try:
            f = image.contents
            if (f.stride, f.bpp, f.order, f.red, f.green, f.blue) != (2560, 32, 0, 0xff0000, 0xff00, 0xff):
                return "Unexpected XImage layout"
            c.memmove(target, f.data, 640 * 480 * 4)
        finally:
            destroy(image)
    elif fields[0] in ("activate", "close-app") and len(fields) == 2:
        return activate(fields[1].lower().encode("ascii"), fields[0] == "close-app")
    elif fields == ["focus"]:
        windows = root_windows(active)
        window = windows[0] if windows else 0
        name = c.c_char_p()
        if window <= 1 or not fetch(display, window, c.byref(name)) or not name:
            return "none"
        try:
            return name.value.decode("utf-8", "replace").replace("\n", " ")[:256]
        finally:
            free(name)
    elif fields[0] == "pointer":
        px, py, b, down = map(int, fields[1:])
        if not motion(display, 0, px, py, 0) or (b and not button(display, b, down, 0)):
            return "XTest pointer failed"
        if not batch:
            sync(display, 0)
    elif fields[0] == "key":
        code = keycode(display, int(fields[1]))
        if not code or not key(display, code, int(fields[2]), 0):
            return "XTest key failed"
        if not batch:
            sync(display, 0)
    else:
        return "Unknown desktop command"
    return "OK"


for line in sys.stdin:
    print(command(line.split()), flush=True)
plane.close()
bind(x, "XCloseDisplay", integer, ptr)(display)
