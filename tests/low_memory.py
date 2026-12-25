"""A tab outlives a moment without memory (Windows): python tests/low_memory.py [ccc.exe]

Runs one tab process without a window and talks to it as a window does (src/channel.h). A job object takes its memory away
while it has to draw a much larger screen, and gives it back 3 seconds later. The computer's own memory is not touched."""
import ctypes as C, os, struct, subprocess, sys, tempfile, threading, time
from ctypes import wintypes as W

SIZE, METRICS, READY, CLOSE, FRAME = 1, 2, 3, 4, 5
PROCESS_MEMORY, KILL_ON_CLOSE = 0x100, 0x2000
k = C.WinDLL("kernel32", use_last_error=True)
k.CreateJobObjectW.restype = W.HANDLE
k.AssignProcessToJobObject.argtypes = [W.HANDLE, W.HANDLE]
k.SetInformationJobObject.argtypes = [W.HANDLE, C.c_int, C.c_void_p, W.DWORD]
k.SetErrorMode(0x8003)  # inherited: a tab that crashes shows no message

here = os.path.dirname(os.path.abspath(__file__))
exe = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, "..", "bin", "ccc.exe"))
job = k.CreateJobObjectW(None, None)


def limit(flags, size=0):
    x64 = C.sizeof(C.c_void_p) == 8
    info = (C.c_ubyte * (144 if x64 else 112))()  # JOBOBJECT_EXTENDED_LIMIT_INFORMATION
    C.c_uint32.from_buffer(info, 16).value = flags | KILL_ON_CLOSE
    C.c_size_t.from_buffer(info, 112 if x64 else 96).value = size
    assert k.SetInformationJobObject(job, 9, info, C.sizeof(info)), C.get_last_error()


with tempfile.TemporaryDirectory(prefix="ccc_low_memory_", ignore_cleanup_errors=True) as settings:
    limit(0)
    tab = subprocess.Popen([exe, "--tab"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, creationflags=8,  # DETACHED_PROCESS
                           env=dict(os.environ, APPDATA=settings), cwd=settings)
    assert k.AssignProcessToJobObject(job, int(tab._handle)), C.get_last_error()
    shown = []

    def send(kind, body=b""):
        tab.stdin.write(struct.pack("<II", kind, len(body)) + body)
        tab.stdin.flush()

    def read():
        while len(head := tab.stdout.read(8)) == 8:
            kind, size = struct.unpack("<II", head)
            body = tab.stdout.read(size)
            if kind == FRAME:
                shown.append(struct.unpack_from("<ii", body))
                try: send(READY)
                except OSError: return

    def drawn(cols, seconds):
        end = time.time() + seconds
        while time.time() < end and tab.poll() is None:
            if any(c >= cols for c, _ in shown): return True
            time.sleep(.05)
        return False

    threading.Thread(target=read, daemon=True).start()
    send(METRICS, struct.pack("<8i", 8, 16, 12, 14, 15, 8, 9, 12) + struct.pack("<If", 0, 12))
    send(SIZE, struct.pack("<ii", 812, 480))
    ok = drawn(90, 15)
    print("pass" if ok else "FAIL", "the tab draws")
    limit(PROCESS_MEMORY, 1 << 20)
    send(SIZE, struct.pack("<ii", 6012, 4800))
    starved = not drawn(700, 3)
    alive = tab.poll() is None
    print("pass" if starved else "FAIL", "no memory for the larger screen")
    print("pass" if alive else "FAIL", "the tab lives on" + ("" if alive else ": exit code %#x" % (tab.returncode & 0xFFFFFFFF)))
    limit(0)
    back = alive and drawn(700, 10)
    print("pass" if back else "FAIL", "it draws when there is memory again")
    if tab.poll() is None:
        send(CLOSE)
        try: tab.wait(10)
        except subprocess.TimeoutExpired: tab.kill()
sys.exit(not (ok and starved and alive and back))
