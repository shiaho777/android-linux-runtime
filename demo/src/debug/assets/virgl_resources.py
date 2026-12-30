import ctypes as c
import hashlib
import os
import struct
import sys

os.environ.update(DISPLAY=":1", LIBGL_ALWAYS_SOFTWARE="0")
egl = c.CDLL("libEGL.so.1")
gl = c.CDLL("libGLESv2.so.2")
ptr = c.c_void_p
num = c.c_int
uint = c.c_uint
ref = c.byref


def call(lib, name, result, *args):
    func = getattr(lib, name)
    func.restype = result
    func.argtypes = [type(x) for x in args]
    return func(*args)


def ints(*values):
    return (num * len(values))(*values)


def require(ok, where):
    if not ok:
        raise RuntimeError(where + " EGL=%x GL=%x" % (egl.eglGetError(), gl.glGetError()))


def handle(gen):
    obj = uint()
    gen(1, ref(obj))
    require(obj.value, "allocate")
    return obj.value


def context():
    display = ptr(call(egl, "eglGetDisplay", ptr, ptr()))
    require(display and egl.eglInitialize(display, None, None), "initialize")
    config = ptr()
    count = num()
    attribs = ints(0x3033, 1, 0x3040, 64, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8, 0x3038)
    require(egl.eglChooseConfig(display, attribs, ref(config), 1, ref(count)) and count.value, "config")
    surface = ptr(call(egl, "eglCreatePbufferSurface", ptr, display, config, ints(0x3057, 32, 0x3056, 32, 0x3038)))
    ctx = ptr(call(egl, "eglCreateContext", ptr, display, config, ptr(), ints(0x3098, 3, 0x3038)))
    require(surface and ctx and egl.eglMakeCurrent(display, surface, surface, ctx), "context")
    renderer = call(gl, "glGetString", c.c_char_p, num(0x1F01))
    require(renderer and b"virgl" in renderer.lower(), repr(renderer))
    print(renderer.decode(), file=sys.stderr)


def shader(program, kind, source):
    obj = gl.glCreateShader(kind)
    gl.glShaderSource(obj, 1, ref(c.c_char_p(source)), None)
    gl.glCompileShader(obj)
    status = num()
    gl.glGetShaderiv(obj, 0x8B81, ref(status))
    require(status.value, "compile")
    gl.glAttachShader(program, obj)
    buf = c.create_string_buffer(4096)
    gl.glGetShaderSource(obj, len(buf), None, buf)
    return buf.value


def render(texture, vertices, vertex, fragment):
    texture_id = handle(gl.glGenTextures)
    gl.glBindTexture(0x0DE1, texture_id)
    for param in (0x2801, 0x2800):
        gl.glTexParameteri(0x0DE1, param, 0x2600)
    gl.glTexImage2D(0x0DE1, 0, 0x8058, 32, 32, 0, 0x1908, 0x1401, texture)
    gl.glBindFramebuffer(0x8D40, handle(gl.glGenFramebuffers))
    gl.glFramebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, texture_id, 0)
    require(gl.glCheckFramebufferStatus(0x8D40) == 0x8CD5, "texture")
    texels = c.create_string_buffer(4096)
    gl.glReadPixels(0, 0, 32, 32, 0x1908, 0x1401, texels)
    gl.glBindFramebuffer(0x8D40, 0)
    gl.glBindBuffer(0x8892, handle(gl.glGenBuffers))
    gl.glBufferData(0x8892, c.c_ssize_t(len(vertices)), vertices, 0x88E4)
    mapped = call(gl, "glMapBufferRange", ptr, num(0x8892), c.c_ssize_t(0), c.c_ssize_t(len(vertices)), num(1))
    require(mapped, "map VBO")
    data = c.string_at(mapped, len(vertices))
    require(gl.glUnmapBuffer(0x8892), "unmap")
    program = gl.glCreateProgram()
    vs = shader(program, 0x8B31, vertex)
    fs = shader(program, 0x8B30, fragment)
    gl.glBindAttribLocation(program, 0, b"pos")
    gl.glLinkProgram(program)
    linked = num()
    gl.glGetProgramiv(program, 0x8B82, ref(linked))
    require(linked.value, "link")
    gl.glUseProgram(program)
    gl.glVertexAttribPointer(0, 2, 0x1406, 0, 0, None)
    gl.glEnableVertexAttribArray(0)
    gl.glViewport(0, 0, 32, 32)
    gl.glDrawArrays(5, 0, 4)
    pixels = c.create_string_buffer(4096)
    gl.glReadPixels(0, 0, 32, 32, 0x1908, 0x1401, pixels)
    require(gl.glGetError() == 0 and len(set(pixels.raw)) > 200, "draw")
    require((texels.raw, data, vs, fs) == (texture, vertices, vertex, fragment), "resource mismatch")
    return texels.raw + data + vs + b"\0" + fs + b"\0" + hashlib.sha256(pixels.raw).digest()


context()
saved = sys.stdin.buffer.read()
if saved:
    v, f = saved[4128:-32].split(b"\0")[:2]
    result = render(saved[:4096], saved[4096:4128], v, f)
    require(result == saved, "restored frame mismatch")
else:
    result = render(os.urandom(4096), struct.pack("<8f", -1, -1, 1, -1, -1, 1, 1, 1),
                    b"attribute vec2 pos; varying vec2 uv; void main(){uv=pos*0.5+0.5;gl_Position=vec4(pos,0.,1.);}",
                    b"precision mediump float; varying vec2 uv; uniform sampler2D tex; void main(){gl_FragColor=texture2D(tex,uv).bgra;}")
sys.stdout.buffer.write(result)
