"""Run in the signed-in user's Windows session. Requires hidapi and comtypes."""
import ctypes as c
from ctypes import wintypes as w
import time
from comtypes import COMError, client
from flick_link import Link

client.GetModule("UIAutomationCore.dll")
from comtypes.gen import UIAutomationClient as uia
automation = client.CreateObject(uia.CUIAutomation, interface=uia.IUIAutomation)
user = c.WinDLL("user32", use_last_error=True)
user.GetForegroundWindow.restype = w.HWND


def focus():
    try:
        el = automation.GetFocusedElement()
        if el.CurrentControlType not in (50004, 50030) or el.CurrentIsPassword or not el.CurrentIsEnabled:
            return None
        rid = tuple(el.GetRuntimeId() or ())
        win = user.GetForegroundWindow()
        return (win, el.CurrentProcessId, rid) if win and rid and el.CurrentHasKeyboardFocus else None
    except (COMError, ValueError, AttributeError):
        return None


class Keyboard(c.Structure):
    _fields_ = [("vk", w.WORD), ("scan", w.WORD), ("flags", w.DWORD),
                ("time", w.DWORD), ("extra", c.c_size_t)]


class Mouse(c.Structure):
    _fields_ = [("x", w.LONG), ("y", w.LONG), ("data", w.DWORD), ("flags", w.DWORD),
                ("time", w.DWORD), ("extra", c.c_size_t)]


class InputData(c.Union):
    _fields_ = [("keyboard", Keyboard), ("mouse", Mouse)]


class Input(c.Structure):
    _fields_ = [("kind", w.DWORD), ("data", InputData)]


def insert(field, text):
    raw = text.encode("utf-16-le")
    events = (Input * len(raw))()
    for i in range(0, len(raw), 2):
        unit = int.from_bytes(raw[i:i+2], "little")
        for j in range(2):
            events[i+j].kind = 1
            events[i+j].data.keyboard = Keyboard(0, unit, 4 | (2*j), 0, 0)
    if focus() != field:
        return False
    return user.SendInput(len(events), events, c.sizeof(Input)) == len(events)


if __name__ == "__main__":
    link = Link()
    while True:
        link.step(focus, insert)
        time.sleep(.045)
