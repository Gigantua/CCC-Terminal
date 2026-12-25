"""Moves tabs between ccc windows (Windows): python tests/tab_move.py [ccc.exe]

Every ccc runs from a copy, with its own settings folder and on a desktop of its own, so nothing shows on the screen and
the user's windows and settings are not touched. The mouse and the keys are posted messages. The cases run at the same
time, each in a process of its own: python tests/tab_move.py ccc.exe "join covered" runs one."""
import ctypes as C, json, os, shutil, subprocess, sys, tempfile, time
from ctypes import wintypes as W

u, k = C.WinDLL("user32", use_last_error=True), C.WinDLL("kernel32", use_last_error=True)
ENUM = C.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)
u.CreateDesktopW.restype = W.HANDLE
u.CreateDesktopW.argtypes = [W.LPCWSTR, C.c_void_p, C.c_void_p, W.DWORD, W.DWORD, C.c_void_p]
u.SetThreadDesktop.argtypes = u.CloseDesktop.argtypes = [W.HANDLE]
u.EnumDesktopWindows.argtypes = [W.HANDLE, ENUM, W.LPARAM]
u.PostMessageW.argtypes = [W.HWND, W.UINT, W.WPARAM, W.LPARAM]
u.SetWindowPos.argtypes = [W.HWND, W.HWND] + [C.c_int] * 4 + [W.UINT]
k.CreateJobObjectW.restype = W.HANDLE
k.AssignProcessToJobObject.argtypes = [W.HANDLE, W.HANDLE]
k.TerminateJobObject.argtypes = [W.HANDLE, W.UINT]
k.SetInformationJobObject.argtypes = [W.HANDLE, C.c_int, C.c_void_p, W.DWORD]
u.SendMessageW.argtypes = [W.HWND, W.UINT, W.WPARAM, W.LPARAM]


class STARTUPINFO(C.Structure):
    _fields_ = [("cb", W.DWORD), ("r", W.LPWSTR), ("lpDesktop", W.LPWSTR), ("title", W.LPWSTR)] + \
               [(n, W.DWORD) for n in ("x", "y", "w", "h", "cw", "ch", "fill", "flags")] + \
               [("show", W.WORD), ("n2", W.WORD), ("r2", C.c_void_p), ("i", W.HANDLE), ("o", W.HANDLE), ("e", W.HANDLE)]


class PROCESS_INFORMATION(C.Structure):
    _fields_ = [("process", W.HANDLE), ("thread", W.HANDLE), ("pid", W.DWORD), ("tid", W.DWORD)]


k.CreateProcessW.argtypes = [W.LPCWSTR, W.LPWSTR, C.c_void_p, C.c_void_p, W.BOOL, W.DWORD, W.LPCWSTR, W.LPCWSTR, C.c_void_p, C.c_void_p]

here = os.path.dirname(os.path.abspath(__file__))
exe = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, "..", "bin", "ccc.exe"))
CASES = ("join plain", "join covered", "tear plain", "tear covered")
if len(sys.argv) < 3:
    runs = [subprocess.Popen([sys.executable, __file__, exe, c], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True) for c in CASES]
    try:
        for r in runs: print(r.communicate(timeout=90)[0], end="", flush=True)
    finally:
        for r in runs: r.kill()
    sys.exit(any(r.returncode for r in runs))

root = tempfile.mkdtemp(prefix="ccc_tab_move_")
name = "ccc_test_%d" % os.getpid()
desktop = u.CreateDesktopW(name, None, None, 0, 0x10000000, None)
assert desktop and u.SetThreadDesktop(desktop), C.get_last_error()
job = k.CreateJobObjectW(None, None)
# JOBOBJECT_EXTENDED_LIMIT_INFORMATION with KILL_ON_JOB_CLOSE: whatever ends the test ends its ccc processes too.
limits = (C.c_ubyte * (144 if C.sizeof(C.c_void_p) == 8 else 112))()
C.c_uint32.from_buffer(limits, 16).value = 0x2000
assert k.SetInformationJobObject(job, 9, limits, C.sizeof(limits)), C.get_last_error()
failed = 0


def wait(what, seconds=15):
    end = time.time() + seconds
    while time.time() < end:
        r = what()
        if r: return r
        time.sleep(0.05)
    return what()


def windows():
    found = []
    def each(h, _):
        cls = C.create_unicode_buffer(16)
        u.GetClassNameW(W.HWND(h), cls, 16)
        if cls.value == "ccc" and u.IsWindowVisible(W.HWND(h)): found.append(h)
        return True
    u.EnumDesktopWindows(desktop, ENUM(each), 0)
    return found


class Case:
    def __init__(self, title, warm):
        self.title, self.n = title, 0
        self.dir = os.path.join(root, title.replace(" ", "_"))
        settings = os.path.join(self.dir, "ccc")
        os.makedirs(settings)
        shutil.copy(exe, os.path.join(self.dir, "ccc.exe"))
        with open(os.path.join(settings, ".usersettings"), "w") as f:
            json.dump({"prewarm": {"cmd": ""} if warm else {}}, f)

    def check(self, what, ok):
        global failed
        failed += not ok
        print("%s %s: %s" % ("PASS" if ok else "FAIL", self.title, what), flush=True)

    def window(self, x):
        """A new window at x; --nowrap keeps it from using the login's hidden ccc."""
        before = windows()
        env = dict(os.environ, APPDATA=self.dir, CCC_GPU="0", CCC_TRACE=os.path.join(self.dir, "trace.txt"))
        env.pop("CCC_TRACE_T0", None)
        block = C.create_unicode_buffer("\0".join("%s=%s" % e for e in sorted(env.items(), key=lambda e: e[0].upper())) + "\0\0")
        si, pi = STARTUPINFO(cb=C.sizeof(STARTUPINFO), lpDesktop=name), PROCESS_INFORMATION()
        path = os.path.join(self.dir, "ccc.exe")
        line = C.create_unicode_buffer('"%s" --nowrap --vsync 1' % path)
        # Suspended until it is in the job, which ends everything a failed test leaves behind.
        ok = k.CreateProcessW(path, line, None, None, False, 0x400 | 0x8 | 0x4, C.cast(block, W.LPCWSTR), self.dir, C.byref(si), C.byref(pi))
        assert ok, C.get_last_error()
        k.AssignProcessToJobObject(job, W.HANDLE(pi.process))
        k.ResumeThread(W.HANDLE(pi.thread))
        new = wait(lambda: [w for w in windows() if w not in before])
        assert new, "no window"
        u.SetWindowPos(new[0], None, x, 50, 700, 400, 0x4 | 0x10)
        return new[0]

    def type(self, w, text):
        for c in text: u.PostMessageW(w, 0x102, ord(c), 1)
        u.PostMessageW(w, 0x100, 0x0D, 0x1C0001)
        u.PostMessageW(w, 0x101, 0x0D, 0xC01C0001)

    def ask(self, w, variable="CCC_TAB"):
        """A variable of the program that reads the keys of the window: by default the pid of its tab process."""
        self.n += 1
        out = os.path.join(self.dir, "out%d.txt" % self.n)
        # Under its name only when it is written, so that it is not read too early.
        self.type(w, 'echo %%%s%%> "%s.tmp"&ren "%s.tmp" out%d.txt' % (variable, out, out, self.n))
        return wait(lambda: os.path.exists(out) and open(out).read().strip(), 8) or "no answer %d" % self.n

    def drag(self, w, at, to):
        """Drags the tab under a point of the window's strip to a point on the screen."""
        p = W.POINT(*to)
        u.ScreenToClient(W.HWND(w), C.byref(p))
        steps = [(at[0] + (p.x - at[0]) * i // 6, at[1] + (p.y - at[1]) * i // 6) for i in range(1, 7)]
        pack = lambda q: (q[1] & 0xFFFF) << 16 | q[0] & 0xFFFF
        u.PostMessageW(w, 0x201, 1, pack(at))
        for q in steps: u.PostMessageW(w, 0x200, 1, pack(q))
        u.PostMessageW(w, 0x202, 0, pack(steps[-1]))

    def cover(self, w):
        """Runs the prewarmed cmd; the pids of the tab it was typed in and of its own."""
        time.sleep(2)  # until it waits for input
        below = self.ask(w)
        self.type(w, "cmd")
        time.sleep(1)
        above = self.ask(w)
        self.check("cmd came from the background", below.isdigit() and above.isdigit() and below != above)
        return below, above


def join(title, warm):
    c = Case(title, warm)
    a, b = c.window(20), c.window(800)
    first = c.ask(b)
    below, above = c.cover(a) if warm else (None, c.ask(a))
    if warm:
        # A program that the one from the background started.
        c.type(a, 'cmd /k "set INNER=yes"')
        time.sleep(1)
        c.check("a program runs in cmd", c.ask(a, "INNER") == "yes")
    c.drag(a, (40, 20), (1200, 250))
    c.check("the window without tabs closes", wait(lambda: windows() == [b]))
    c.check("the program runs on in the other window", c.ask(b) == above)
    if warm:
        c.check("so does the program in it", c.ask(b, "INNER") == "yes")
        c.type(b, "exit")
        time.sleep(1)
        c.check("then cmd is back", c.ask(b, "INNER") == "%INNER%" and c.ask(b) == above)
        c.type(b, "exit")
        time.sleep(1)
        c.check("its prompt is back when it ends", c.ask(b) == below)
    c.type(b, "exit")
    time.sleep(1)
    c.check("the other window's own tab is next", c.ask(b) == first)
    c.type(b, "exit")
    c.check("nothing is left", wait(lambda: not windows()))


def tear(title, warm):
    c = Case(title, warm)
    a = c.window(20)
    below, above = c.cover(a) if warm else (None, c.ask(a))
    c.drag(a, (40, 20), (900, 600))
    time.sleep(1)
    c.check("an only tab stays in its window", windows() == [a])
    # The button for a new tab follows the only one, which is 32 columns wide: a click on every spot right of 28 columns of
    # 8 pixels, until there is one. What else is there moves the window and takes no clicks.
    tabs = lambda: open(os.path.join(c.dir, "trace.txt")).read().count(" arguments: 3\n")
    before = tabs()
    for x in range(290, 520, 10):
        # On the tab itself this is a click that selects it, right of the button it is nothing.
        u.PostMessageW(a, 0x201, 1, 20 << 16 | x)
        u.PostMessageW(a, 0x202, 0, 20 << 16 | x)
        if wait(lambda: tabs() > before, 0.4): break
    time.sleep(1)
    second = c.ask(a)
    c.check("a second tab is open", second.isdigit() and second not in (above, below))
    c.drag(a, (40, 20), (900, 600))
    new = wait(lambda: [w for w in windows() if w != a])
    c.check("a new window opens", bool(new))
    if not new: return
    time.sleep(1)
    c.check("the program runs on in the new window", c.ask(new[0]) == above)
    if warm:
        c.type(new[0], "exit")
        time.sleep(1)
        c.check("its prompt is back when it ends", c.ask(new[0]) == below)
    c.type(a, "exit")
    c.check("nothing of it stayed in the old window", wait(lambda: windows() == new))
    c.type(new[0], "exit")
    c.check("nothing is left", wait(lambda: not windows()))


try:
    kind = sys.argv[2]
    (join if kind.startswith("join") else tear)(kind, kind.endswith("covered"))
finally:
    k.TerminateJobObject(job, 1)
    time.sleep(0.5)
    if failed: print("traces in", root)
    else: shutil.rmtree(root, ignore_errors=True)
sys.exit(failed > 0)
