"""
DDNet YOLO Overlay — внешний AI-оверлей поверх DDNet
=====================================================

Режим 1 (--mode detect): рисует зелёные прямоугольники вокруг всех найденных tee
Режим 2 (--mode aimbot):  то же + двигает мышь к ближайшему tee

Запуск:
    python ddnet_yolo_overlay.py --model best.pt --mode detect
    python ddnet_yolo_overlay.py --model best.pt --mode aimbot

Клавиши во время работы:
    F1  — переключить режим detect / aimbot
    F2  — показать/скрыть overlay
    ESC — выход
"""

import argparse
import sys
import time
import math
import threading
import ctypes
from ctypes import wintypes

import numpy as np

try:
    import mss
except ImportError:
    print("[ОШИБКА] Установи mss:  pip install mss")
    sys.exit(1)

try:
    import cv2
except ImportError:
    print("[ОШИБКА] Установи opencv-python:  pip install opencv-python")
    sys.exit(1)

try:
    from ultralytics import YOLO
except ImportError:
    print("[ОШИБКА] Установи ultralytics:  pip install ultralytics")
    sys.exit(1)

try:
    import win32api
    import win32con
    import win32gui
    import win32process
    HAS_WIN32 = True
except ImportError:
    print("[ПРЕДУПРЕЖДЕНИЕ] pywin32 не найден — aimbot недоступен. pip install pywin32")
    HAS_WIN32 = False

# ── Win32 SendInput для перемещения мыши ─────────────────────────────────────

PUL = ctypes.POINTER(ctypes.c_ulong)

class KeyBdInput(ctypes.Structure):
    _fields_ = [("wVk", ctypes.c_ushort), ("wScan", ctypes.c_ushort),
                ("dwFlags", ctypes.c_ulong), ("time", ctypes.c_ulong),
                ("dwExtraInfo", PUL)]

class HardwareInput(ctypes.Structure):
    _fields_ = [("uMsg", ctypes.c_ulong), ("wParamL", ctypes.c_short),
                ("wParamH", ctypes.c_ushort)]

class MouseInput(ctypes.Structure):
    _fields_ = [("dx", ctypes.c_long), ("dy", ctypes.c_long),
                ("mouseData", ctypes.c_ulong), ("dwFlags", ctypes.c_ulong),
                ("time", ctypes.c_ulong), ("dwExtraInfo", PUL)]

class Input_I(ctypes.Union):
    _fields_ = [("ki", KeyBdInput), ("mi", MouseInput), ("hi", HardwareInput)]

class Input(ctypes.Structure):
    _fields_ = [("type", ctypes.c_ulong), ("ii", Input_I)]

MOUSEEVENTF_MOVE = 0x0001
INPUT_MOUSE = 0


def move_mouse_relative(dx: int, dy: int):
    """Переместить мышь на (dx, dy) пикселей относительно текущей позиции."""
    extra = ctypes.c_ulong(0)
    ii_ = Input_I()
    ii_.mi = MouseInput(dx, dy, 0, MOUSEEVENTF_MOVE, 0, ctypes.pointer(extra))
    command = Input(INPUT_MOUSE, ii_)
    ctypes.windll.user32.SendInput(1, ctypes.pointer(command), ctypes.sizeof(command))


def move_mouse_to(x: int, y: int):
    """Переместить мышь в абсолютные координаты экрана."""
    screen_w = ctypes.windll.user32.GetSystemMetrics(0)
    screen_h = ctypes.windll.user32.GetSystemMetrics(1)
    nx = int(x * 65535 / screen_w)
    ny = int(y * 65535 / screen_h)
    extra = ctypes.c_ulong(0)
    ii_ = Input_I()
    ii_.mi = MouseInput(nx, ny, 0, MOUSEEVENTF_MOVE | 0x8000, 0, ctypes.pointer(extra))
    command = Input(INPUT_MOUSE, ii_)
    ctypes.windll.user32.SendInput(1, ctypes.pointer(command), ctypes.sizeof(command))

# ── Поиск окна DDNet ──────────────────────────────────────────────────────────

DDNET_TITLES = ["DDNet", "Teeworlds"]


def find_ddnet_window():
    """Возвращает HWND и rect (left, top, width, height) окна DDNet."""
    result = []

    def enum_cb(hwnd, _):
        if not win32gui.IsWindowVisible(hwnd):
            return
        title = win32gui.GetWindowText(hwnd)
        for t in DDNET_TITLES:
            if t.lower() in title.lower():
                rect = win32gui.GetWindowRect(hwnd)
                left, top, right, bottom = rect
                result.append((hwnd, left, top, right - left, bottom - top))
        return True

    if HAS_WIN32:
        win32gui.EnumWindows(enum_cb, None)
    return result[0] if result else None


def get_client_area(hwnd):
    """Возвращает координаты клиентской области окна (без рамок)."""
    if not HAS_WIN32:
        return None
    pt = wintypes.POINT(0, 0)
    ctypes.windll.user32.ClientToScreen(hwnd, ctypes.byref(pt))
    cr = wintypes.RECT()
    ctypes.windll.user32.GetClientRect(hwnd, ctypes.byref(cr))
    return {"left": pt.x, "top": pt.y,
            "width": cr.right - cr.left,
            "height": cr.bottom - cr.top}

# ── Горячие клавиши (polling) ─────────────────────────────────────────────────

VK_F1 = 0x70
VK_F2 = 0x71
VK_ESCAPE = 0x1B

def is_key_pressed(vk: int) -> bool:
    return bool(ctypes.windll.user32.GetAsyncKeyState(vk) & 0x8000)

# ── Overlay рисование через OpenCV окно ──────────────────────────────────────

class OverlayWindow:
    """Прозрачное окно-оверлей поверх DDNet."""

    def __init__(self, title="DDNet YOLO AI"):
        self.title = title
        self.running = True
        self.visible = True
        self.frame = None
        self.lock = threading.Lock()
        self._hwnd = None
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()

    def _run(self):
        cv2.namedWindow(self.title, cv2.WINDOW_NORMAL | cv2.WINDOW_FREERATIO)
        # Пытаемся сделать окно прозрачным через WS_EX_LAYERED (только Win32)
        if HAS_WIN32:
            hwnd = win32gui.FindWindow(None, self.title)
            if hwnd:
                self._hwnd = hwnd
                ex_style = win32gui.GetWindowLong(hwnd, win32con.GWL_EXSTYLE)
                win32gui.SetWindowLong(hwnd, win32con.GWL_EXSTYLE,
                                       ex_style | win32con.WS_EX_LAYERED | win32con.WS_EX_TOPMOST)
                win32gui.SetWindowPos(hwnd, win32con.HWND_TOPMOST, 0, 0, 0, 0,
                                      win32con.SWP_NOMOVE | win32con.SWP_NOSIZE)

        while self.running:
            with self.lock:
                f = self.frame
            if f is not None and self.visible:
                cv2.imshow(self.title, f)
            key = cv2.waitKey(1) & 0xFF
            if key == 27:  # ESC
                self.running = False
        cv2.destroyAllWindows()

    def update(self, frame):
        with self.lock:
            self.frame = frame

    def stop(self):
        self.running = False

# ── Главный класс ─────────────────────────────────────────────────────────────

class DDNetYoloAI:
    # Цвета (BGR)
    COLOR_BOX     = (0, 255, 0)       # зелёный — bbox
    COLOR_NEAREST = (0, 0, 255)       # красный  — ближайший tee
    COLOR_TEXT    = (255, 255, 255)   # белый
    COLOR_AIM_DOT = (0, 255, 255)     # жёлто-cyan — точка прицела

    # Порог уверенности YOLO
    CONF_THRESHOLD = 0.35

    # Скорость наведения: 1.0 = мгновенный снап прямо в центр, 0.5 = очень быстрое
    AIM_SMOOTHING = 0.95

    # Коэффициент компактности рамки (0.75-0.8 делает аккуратные рамки по контуру тишки)
    BOX_SCALE = 0.78

    def __init__(self, model_path: str, mode: str = "detect"):
        print(f"[AI] Загрузка модели: {model_path}")
        self.model = YOLO(model_path)
        self.mode = mode          # "detect" | "aimbot"
        self.overlay_visible = True
        self.running = True

        # Захват экрана
        self.sct = mss.mss()

        # Состояние aimbot
        self.aim_target = None    # (x, y) пиксели экрана

        print(f"[AI] Режим: {self.mode.upper()}")
        print("[AI] F1 — переключить режим | F2 — скрыть overlay | ESC — выход")

    # ── Скриншот ─────────────────────────────────────────────────────────────

    def _get_capture_region(self):
        """Возвращает регион захвата — клиентскую область DDNet или весь экран."""
        if HAS_WIN32:
            info = find_ddnet_window()
            if info:
                hwnd, l, t, w, h = info
                ca = get_client_area(hwnd)
                if ca:
                    return ca, (l, t)
        # Fallback — весь экран
        m = self.sct.monitors[1]
        return {"left": m["left"], "top": m["top"],
                "width": m["width"], "height": m["height"]}, (m["left"], m["top"])

    def _capture(self):
        region, origin = self._get_capture_region()
        img = np.array(self.sct.grab(region))[:, :, :3]  # BGR
        return img, region, origin

    # ── Inference ────────────────────────────────────────────────────────────

    def _detect(self, frame_bgr):
        """Запускает YOLO и возвращает список боксов [(x1,y1,x2,y2,conf,cls_name)]."""
        results = self.model(frame_bgr, conf=self.CONF_THRESHOLD, verbose=False)
        boxes = []
        for r in results:
            for box in r.boxes:
                x1, y1, x2, y2 = map(int, box.xyxy[0].tolist())
                conf = float(box.conf[0])
                cls_id = int(box.cls[0])
                cls_name = self.model.names.get(cls_id, str(cls_id))
                boxes.append((x1, y1, x2, y2, conf, cls_name))
        return boxes

    # ── Aimbot ───────────────────────────────────────────────────────────────

    def _do_aimbot(self, boxes, region, origin):
        """Двигает мышь к ближайшему обнаруженному tee."""
        if not boxes:
            return

        # Текущая позиция мыши
        cursor_x, cursor_y = win32api.GetCursorPos() if HAS_WIN32 else (0, 0)

        # Находим ближайший бокс к курсору
        best = None
        best_dist = float("inf")
        for x1, y1, x2, y2, conf, _ in boxes:
            cx = (x1 + x2) // 2 + origin[0]
            cy = (y1 + y2) // 2 + origin[1]
            dist = math.hypot(cx - cursor_x, cy - cursor_y)
            if dist < best_dist:
                best_dist = dist
                best = (cx, cy)

        if best is None:
            return

        tx, ty = best

        if self.AIM_SMOOTHING >= 0.90:
            # Мгновенный перенос курсора ровно в центр тишки
            move_mouse_relative(tx - cursor_x, ty - cursor_y)
        else:
            # Плавное наведение
            dx = int((tx - cursor_x) * self.AIM_SMOOTHING)
            dy = int((ty - cursor_y) * self.AIM_SMOOTHING)
            if abs(dx) > 0 or abs(dy) > 0:
                move_mouse_relative(dx, dy)

        self.aim_target = best

    # ── Рисование оверлея ────────────────────────────────────────────────────

    def _draw_overlay(self, frame, boxes, region, origin):
        """Рисует прямоугольники и метки на кадре."""
        cursor_x, cursor_y = (win32api.GetCursorPos() if HAS_WIN32 else (0, 0))

        # Определяем ближайший бокс
        nearest_idx = -1
        best_dist = float("inf")
        for i, (x1, y1, x2, y2, conf, _) in enumerate(boxes):
            cx = (x1 + x2) // 2 + origin[0]
            cy = (y1 + y2) // 2 + origin[1]
            dist = math.hypot(cx - cursor_x, cy - cursor_y)
            if dist < best_dist:
                best_dist = dist
                nearest_idx = i

        for i, (rx1, ry1, rx2, ry2, conf, cls_name) in enumerate(boxes):
            color = self.COLOR_NEAREST if (i == nearest_idx and self.mode == "aimbot") else self.COLOR_BOX
            thickness = 2 if i == nearest_idx else 1

            # Уменьшаем рамку к центру для компактного и аккуратного вида
            cx = (rx1 + rx2) // 2
            cy = (ry1 + ry2) // 2
            w = int((rx2 - rx1) * self.BOX_SCALE)
            h = int((ry2 - ry1) * self.BOX_SCALE)
            x1 = cx - w // 2
            y1 = cy - h // 2
            x2 = x1 + w
            y2 = y1 + h

            # Прямоугольник
            cv2.rectangle(frame, (x1, y1), (x2, y2), color, thickness)

            # Уголки (эффектно выглядит)
            corner = 12
            for sx, sy, ex, ey in [
                (x1, y1, x1 + corner, y1), (x1, y1, x1, y1 + corner),
                (x2, y1, x2 - corner, y1), (x2, y1, x2, y1 + corner),
                (x1, y2, x1 + corner, y2), (x1, y2, x1, y2 - corner),
                (x2, y2, x2 - corner, y2), (x2, y2, x2, y2 - corner),
            ]:
                cv2.line(frame, (sx, sy), (ex, ey), color, 2)

            # Метка
            label = f"tee {conf:.0%}"
            label_y = max(y1 - 8, 12)
            cv2.putText(frame, label, (x1, label_y),
                        cv2.FONT_HERSHEY_SIMPLEX, 0.5, color, 1, cv2.LINE_AA)

        # HUD — режим и кол-во tee
        mode_txt = f"MODE: {self.mode.upper()}  |  TEE: {len(boxes)}"
        cv2.putText(frame, mode_txt, (10, 22),
                    cv2.FONT_HERSHEY_SIMPLEX, 0.6, (0, 200, 255), 2, cv2.LINE_AA)

        # Крестик прицела в aimbot
        if self.mode == "aimbot" and self.aim_target:
            ax = self.aim_target[0] - origin[0]
            ay = self.aim_target[1] - origin[1]
            r = 8
            cv2.line(frame, (ax - r, ay), (ax + r, ay), self.COLOR_AIM_DOT, 2)
            cv2.line(frame, (ax, ay - r), (ax, ay + r), self.COLOR_AIM_DOT, 2)
            cv2.circle(frame, (ax, ay), r + 2, self.COLOR_AIM_DOT, 1)

        return frame

    # ── Главный цикл ─────────────────────────────────────────────────────────

    def run(self):
        print("[AI] Запуск... Переключи фокус на DDNet")
        time.sleep(1.5)

        # Создаём окно оверлея
        overlay = OverlayWindow("DDNet YOLO AI")

        # Debounce для горячих клавиш
        f1_was_pressed = False
        f2_was_pressed = False

        fps_timer = time.perf_counter()
        frame_count = 0

        while self.running and overlay.running:
            t0 = time.perf_counter()

            # ── Горячие клавиши ──────────────────────────────────────────────
            f1_now = is_key_pressed(VK_F1)
            if f1_now and not f1_was_pressed:
                self.mode = "aimbot" if self.mode == "detect" else "detect"
                print(f"[AI] Переключено в режим: {self.mode.upper()}")
            f1_was_pressed = f1_now

            f2_now = is_key_pressed(VK_F2)
            if f2_now and not f2_was_pressed:
                self.overlay_visible = not self.overlay_visible
                overlay.visible = self.overlay_visible
                print(f"[AI] Overlay: {'ВИДНО' if self.overlay_visible else 'СКРЫТО'}")
            f2_was_pressed = f2_now

            if is_key_pressed(VK_ESCAPE):
                print("[AI] ESC — выход")
                break

            # ── Захват и детекция ────────────────────────────────────────────
            frame_bgr, region, origin = self._capture()
            boxes = self._detect(frame_bgr)

            # ── Aimbot ───────────────────────────────────────────────────────
            if self.mode == "aimbot" and HAS_WIN32 and boxes:
                self._do_aimbot(boxes, region, origin)

            # ── Overlay ──────────────────────────────────────────────────────
            if self.overlay_visible:
                vis = frame_bgr.copy()
                vis = self._draw_overlay(vis, boxes, region, origin)

                # FPS
                frame_count += 1
                elapsed = time.perf_counter() - fps_timer
                if elapsed >= 1.0:
                    fps = frame_count / elapsed
                    cv2.putText(vis, f"FPS: {fps:.1f}", (vis.shape[1] - 90, 22),
                                cv2.FONT_HERSHEY_SIMPLEX, 0.55, (150, 255, 150), 1)
                    frame_count = 0
                    fps_timer = time.perf_counter()

                # Позиционируем окно оверлея над DDNet
                if HAS_WIN32 and overlay._hwnd:
                    ddnet = find_ddnet_window()
                    if ddnet:
                        _, dl, dt, dw, dh = ddnet
                        win32gui.MoveWindow(overlay._hwnd, dl, dt, dw, dh, True)

                overlay.update(vis)

            # Ограничение FPS (не нагружаем CPU без надобности)
            elapsed_ms = (time.perf_counter() - t0) * 1000
            sleep_ms = max(0, 16 - elapsed_ms)  # ~60 FPS max
            time.sleep(sleep_ms / 1000)

        overlay.stop()
        print("[AI] Завершено.")


# ── Точка входа ───────────────────────────────────────────────────────────────

def main():
    parser = argparse.ArgumentParser(description="DDNet YOLO Overlay")
    parser.add_argument("--model", default="best.pt",
                        help="Путь к модели YOLO (.pt файл)")
    parser.add_argument("--mode", choices=["detect", "aimbot"], default="detect",
                        help="detect = только боксы; aimbot = боксы + наведение мыши")
    parser.add_argument("--conf", type=float, default=0.35,
                        help="Порог уверенности YOLO (0.0–1.0)")
    parser.add_argument("--smoothing", type=float, default=0.25,
                        help="Плавность наведения aimbot (0.05–1.0)")
    args = parser.parse_args()

    ai = DDNetYoloAI(args.model, args.mode)
    ai.CONF_THRESHOLD = args.conf
    ai.AIM_SMOOTHING = args.smoothing
    ai.run()


if __name__ == "__main__":
    main()
