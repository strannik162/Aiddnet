"""Принудительно ставит в текущей консоли Unicode-шрифт с кириллицей.

Нужно потому, что cmd.exe может открыться с растровым шрифтом, в котором
русские буквы выглядят как квадраты. chcp 65001 меняет кодировку, но не шрифт.
"""

import ctypes
from ctypes import wintypes


class COORD(ctypes.Structure):
    _fields_ = [("X", wintypes.SHORT), ("Y", wintypes.SHORT)]


class CONSOLE_FONT_INFOEX(ctypes.Structure):
    _fields_ = [
        ("cbSize", wintypes.ULONG),
        ("nFont", wintypes.DWORD),
        ("dwFontSize", COORD),
        ("FontFamily", wintypes.UINT),
        ("FontWeight", wintypes.UINT),
        ("FaceName", wintypes.WCHAR * 32),
    ]


def set_console_font(name="Consolas", size=16):
    try:
        kernel32 = ctypes.windll.kernel32
        kernel32.GetStdHandle.restype = wintypes.HANDLE
        kernel32.GetStdHandle.argtypes = [wintypes.DWORD]
        kernel32.SetCurrentConsoleFontEx.restype = wintypes.BOOL
        kernel32.SetCurrentConsoleFontEx.argtypes = [wintypes.HANDLE, wintypes.BOOL, ctypes.POINTER(CONSOLE_FONT_INFOEX)]

        handle = kernel32.GetStdHandle(-11)  # STD_OUTPUT_HANDLE
        if not handle:
            return False

        info = CONSOLE_FONT_INFOEX()
        info.cbSize = ctypes.sizeof(info)
        info.dwFontSize = COORD(0, size)
        info.FontFamily = 54  # FF_MODERN | TMPF_TRUETYPE
        info.FontWeight = 400
        buf = ctypes.create_unicode_buffer(name)
        ctypes.memmove(info.FaceName, buf, ctypes.sizeof(buf))

        return bool(kernel32.SetCurrentConsoleFontEx(handle, False, ctypes.byref(info)))
    except Exception:
        return False


if __name__ == "__main__":
    set_console_font()
