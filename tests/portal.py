"""Exercise the public portal on an isolated X11 session."""
import ctypes as c
import os
from pathlib import Path
import subprocess
import time

from gi.repository import Gio, GLib


FRONTEND = "org.freedesktop.portal.Desktop"
DESKTOP = "/org/freedesktop/portal/desktop"
BACKEND = "org.freedesktop.impl.portal.desktop.xplora"
CHOOSER = "org.freedesktop.portal.FileChooser"
REQUEST = "org.freedesktop.portal.Request"
ROOT = Path(os.environ["XP_TEST_ROOT"])

bus = Gio.bus_get_sync(Gio.BusType.SESSION)
x11 = c.CDLL("libX11.so.6")
xtest = c.CDLL("libXtst.so.6")
uint = c.c_ulong
display_ptr = c.c_void_p
x11.XOpenDisplay.restype = display_ptr
x11.XDefaultRootWindow.argtypes = [display_ptr]
x11.XDefaultRootWindow.restype = uint
x11.XQueryTree.argtypes = [
    display_ptr, uint, c.POINTER(uint), c.POINTER(uint),
    c.POINTER(c.POINTER(uint)), c.POINTER(c.c_uint),
]
x11.XFree.argtypes = [c.c_void_p]
x11.XSetInputFocus.argtypes = [display_ptr, uint, c.c_int, uint]
x11.XKeysymToKeycode.argtypes = [display_ptr, uint]
x11.XKeysymToKeycode.restype = c.c_uint
x11.XFlush.argtypes = [display_ptr]
xtest.XTestFakeKeyEvent.argtypes = [display_ptr, c.c_uint, c.c_int, uint]


def wait_for(operation, label):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        context = GLib.MainContext.default()
        while context.pending():
            context.iteration(False)
        result = operation()
        if result is not None:
            return result
        time.sleep(0.025)
    raise AssertionError(f"Timed out waiting for {label}")


def invoke(destination, path, interface, method, params=None):
    return bus.call_sync(destination, path, interface, method, params, None, 0, 8000, None)


def frontend_ready():
    try:
        result = invoke(
            FRONTEND, DESKTOP, "org.freedesktop.DBus.Properties", "Get",
            GLib.Variant("(ss)", (CHOOSER, "version")),
        )
    except GLib.Error:
        return None
    return result.unpack()


wait_for(frontend_ready, "FileChooser interface")
display = x11.XOpenDisplay(None)
assert display
root_window = x11.XDefaultRootWindow(display)


def find_window(title):
    root, parent, count = uint(), uint(), c.c_uint()
    windows = c.POINTER(uint)()
    assert x11.XQueryTree(
        display, root_window, c.byref(root), c.byref(parent),
        c.byref(windows), c.byref(count),
    )
    found = None
    try:
        for i in range(count.value):
            name = subprocess.run(
                ["xprop", "-id", str(windows[i]), "_NET_WM_NAME"],
                capture_output=True, text=True,
            ).stdout
            if title in name:
                found = windows[i]
    finally:
        if windows:
            x11.XFree(windows)
    return found


def press(window, keysym, modifier=None):
    x11.XSetInputFocus(display, window, 1, 0)
    keycode = x11.XKeysymToKeycode(display, keysym)
    modcode = x11.XKeysymToKeycode(display, modifier) if modifier else None
    if modcode:
        xtest.XTestFakeKeyEvent(display, modcode, True, 0)
    xtest.XTestFakeKeyEvent(display, keycode, True, 0)
    xtest.XTestFakeKeyEvent(display, keycode, False, 0)
    if modcode:
        xtest.XTestFakeKeyEvent(display, modcode, False, 0)
    x11.XFlush(display)


responses = {}


def on_response(connection, sender, path, interface, signal, params, data):
    responses[path] = params.unpack()


bus.signal_subscribe(FRONTEND, REQUEST, "Response", None, None, 0, on_response, None)


def request(method, title, options):
    options["handle_token"] = GLib.Variant("s", title.lower().replace(" ", "_"))
    (handle,) = invoke(
        FRONTEND, DESKTOP, CHOOSER, method,
        GLib.Variant("(ssa{sv})", ("", title, options)),
    ).unpack()
    window = wait_for(lambda: find_window(title), title)
    # File chooser folder enumeration is asynchronous.
    time.sleep(0.5)
    return handle, window


folder = ROOT / "files"
folder.mkdir()
initial = GLib.Variant("ay", os.fsencode(folder) + b"\0")
file_filter = ("Text files", [(0, "*.txt"), (1, "text/plain")])
handle, window = request("SaveFile", "Xplora Save Test", {
    "current_folder": initial,
    "current_name": GLib.Variant("s", "report.txt"),
    "filters": GLib.Variant("a(sa(us))", [file_filter]),
    "choices": GLib.Variant("a(ssa(ss)s)", [("extra", "Extra", [], "true")]),
})
press(window, 0xFF0D)  # Enter
code, results = wait_for(lambda: responses.get(handle), "SaveFile response")
assert code == 0, (code, results)
assert results["uris"] == [(folder / "report.txt").as_uri()], results
assert results["current_filter"] == file_filter, results
assert results["choices"] == [("extra", "true")], results
assert not (folder / "report.txt").exists()
print("PASS SaveFile returns the chosen path, filter and choice")

handle, window = request("OpenFile", "Xplora Open Test", {
    "current_folder": initial, "multiple": GLib.Variant("b", True),
})
press(window, 0xFF1B)  # Escape
code, results = wait_for(lambda: responses.get(handle), "OpenFile cancellation")
assert code == 1 and not results.get("uris"), (code, results)
print("PASS OpenFile cancellation")

(folder / "report.txt").touch()
handle, window = request("SaveFiles", "Xplora Batch Test", {
    "current_folder": initial,
    "files": GLib.Variant("aay", [b"report.txt\0", b"second.txt\0"]),
})
press(window, 0xFF0D)
code, results = wait_for(lambda: responses.get(handle), "SaveFiles response")
assert code == 0, (code, results)
assert [Gio.File.new_for_uri(uri).get_path() for uri in results["uris"]] == [
    str(folder / "report (2).txt"), str(folder / "second.txt"),
], results
print("PASS SaveFiles avoids an existing filename")

handle, window = request("OpenFile", "Xplora Address Test", {"current_folder": initial})
press(window, ord("l"), 0xFFE3)  # Ctrl+L focuses the Xplora address bar
press(window, ord("a"), 0xFFE3)
for char in str(folder / "report.txt"):
    press(window, ord(char.lower()), 0xFFE1 if char.isupper() else None)
press(window, 0xFF0D)
code, results = wait_for(lambda: responses.get(handle), "OpenFile from the address bar")
assert code == 0 and results["uris"] == [(folder / "report.txt").as_uri()], (code, results)
print("PASS a file entered in Xplora’s address bar is returned to the calling app")

second = ROOT / "second"
second.mkdir()
settings = Path(os.environ["XDG_CONFIG_HOME"]) / "xplora" / "settings.ini"
settings.parent.mkdir(parents=True, exist_ok=True)
settings.write_text(f"[general]\nstart_loc={second}\n")
handle, window = request("SaveFiles", "Xplora Tab Test", {
    "current_folder": initial,
    "files": GLib.Variant("aay", [b"from-tab.txt\0"]),
})
press(window, ord(","), 0xFFE3)  # Ctrl+, opens the regular Xplora settings
options_window = wait_for(lambda: find_window("Xplora Options"), "Xplora Options")
press(options_window, 0xFF1B)
wait_for(lambda: True if find_window("Xplora Options") is None else None, "Options closure")
press(window, ord("t"), 0xFFE3)  # Ctrl+T opens the configured start folder
time.sleep(0.5)
press(window, 0xFF0D)
code, results = wait_for(lambda: responses.get(handle), "SaveFiles from the second tab")
assert code == 0 and results["uris"] == [(second / "from-tab.txt").as_uri()], (code, results)
print("PASS chooser exposes Xplora Options and returns the active tab's folder")

handle, window = request("OpenFile", "Xplora Close Test", {
    "directory": GLib.Variant("b", True),
})
invoke(FRONTEND, handle, REQUEST, "Close")
wait_for(lambda: True if find_window("Xplora Close Test") is None else None, "dialog closure")
print("PASS Request.Close destroys the dialog")

try:
    invoke(
        BACKEND, DESKTOP, "org.freedesktop.impl.portal.FileChooser", "OpenFile",
        GLib.Variant("(osssa{sv})", ("/request", "", "", "Unauthorized", {})),
    )
except GLib.Error as error:
    assert error.matches(Gio.dbus_error_quark(), Gio.DBusError.ACCESS_DENIED), error
else:
    raise AssertionError("Backend accepted a direct request")
print("PASS Direct backend calls are denied")
