# DDNet YOLO AI — Инструкция

## Что это?

Два режима AI-детекции tee в DDNet, основанных на твоей обученной YOLO модели (`best.pt`):

| Режим | Что делает |
|-------|-----------|
| **1 — DETECT** | Рисует зелёные прямоугольники вокруг всех найденных tee |
| **2 — AIMBOT** | То же + плавно наводит мышь на ближайшего tee |

---

## Два варианта запуска

### Вариант A: Python Overlay (внешний, не требует пересборки)

Работает **сразу** поверх окна DDNet через захват экрана + YOLO.

```
yolo_ai\run_overlay.bat
```

**Управление:**
- `F1` — переключить режим (detect ↔ aimbot)
- `F2` — показать/скрыть overlay окно
- `ESC` — выход

**Параметры командной строки:**
```bash
python ddnet_yolo_overlay.py --model best.pt --mode detect --conf 0.35 --smoothing 0.2
```

---

### Вариант B: Встроенный C++ компонент (нативный)

После пересборки DDNet — overlay рисуется прямо в игровом движке.
Боксы используют точные данные из сетевого снэпшота (no YOLO inference нужен — данные точнее).

**Управление через консоль DDNet (`~`):**
```
cl_yolo_mode 0    # выключить
cl_yolo_mode 1    # только боксы (detect)
cl_yolo_mode 2    # боксы + aim-assist (aimbot)

cl_yolo_color 0 255 0 200    # цвет боксов (R G B A, 0-255)
```

**Привязка клавиш:**
```
bind f1 toggle cl_yolo_mode 0 1
bind f2 toggle cl_yolo_mode 0 2
```

---

## Установка зависимостей Python

Зависимости уже установлены. Если нужно переустановить:
```
python yolo_ai\install_deps.py
```

Или вручную:
```
pip install ultralytics opencv-python pywin32 mss
```

---

## Как работает Python Overlay

```
DDNet запущен → mss захватывает экран → YOLO детектирует tee →
  Режим 1: cv2 рисует боксы в overlay окне поверх DDNet
  Режим 2: то же + SendInput двигает мышь к центру ближайшего бокса
```

## Как работает C++ компонент

```
Каждый тик → CYoloOverlay::OnRender() →
  Читает m_aClients[i].m_RenderPos из снэпшота →
  Рисует прямоугольники в мировых координатах (Graphics()->QuadsDrawTL)
  Режим 2: вычисляет вектор к ближайшему врагу → lerp в m_Controls.m_aMousePos
```

---

## Структура файлов

```
ddnet/
├── yolo_ai/
│   ├── ddnet_yolo_overlay.py   ← главный Python overlay
│   ├── run_overlay.bat         ← запуск с выбором режима
│   └── install_deps.py         ← установка зависимостей
└── src/game/client/components/
    ├── yolo_overlay.h          ← C++ компонент (заголовок)
    └── yolo_overlay.cpp        ← C++ компонент (реализация)
```

---

## Примечания

> [!NOTE]
> `best.pt` ищется сначала на рабочем столе, потом в папке `yolo_ai\`.
> Скопируй файл в `yolo_ai\best.pt` для удобства.

> [!TIP]
> Для лучшей производительности Python overlay:
> - Уменьши разрешение в настройках DDNet (меньше пикселей = быстрее YOLO)
> - Снизь порог: `--conf 0.25`
> - Используй GPU: убедись что PyTorch видит CUDA (`torch.cuda.is_available()`)

> [!WARNING]
> Aimbot-режим перехватывает управление мышью. Используй только в одиночной игре
> или на серверах, где это разрешено правилами.
