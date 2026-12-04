"""
install_deps.py — установка зависимостей для DDNet YOLO Overlay
Запусти этот файл один раз перед первым использованием overlay.
"""
import subprocess
import sys
import os

PYTHON = sys.executable
PACKAGES = [
    "ultralytics",
    "opencv-python",
    "pywin32",
    "mss",
]

print("=" * 50)
print("  DDNet YOLO AI — установка зависимостей")
print("=" * 50)
print(f"  Python: {PYTHON}")
print()

for pkg in PACKAGES:
    print(f"  Устанавливаю {pkg}...")
    result = subprocess.run(
        [PYTHON, "-m", "pip", "install", pkg, "--quiet"],
        capture_output=True, text=True
    )
    if result.returncode == 0:
        print(f"  ✓ {pkg}")
    else:
        print(f"  ✗ {pkg}: {result.stderr.strip()}")

print()
print("  Готово! Запускай run_overlay.bat")
input("  Нажми Enter для выхода...")
