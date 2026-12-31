# Графика

Код: `gfx/`. Основной путь — framebuffer от Multiboot, запасной — i915 (GMA X3100).

- `gfx_claim`/`gfx_release` передают экран дисплей-серверу, `gfx_present` выводит его кадр.
- Ctrl+Alt+F2 — текстовый tty, Ctrl+Alt+F1 — графика.
- Смена разрешения на ходу работает только на адаптерах Bochs VBE (QEMU, VirtualBox, Bochs).

## `/dev/fb0` (для программ Linux)

Поддерживаются `ioctl FBIOGET_VSCREENINFO` и `write`; формат 32 бита на пиксель, строка `width * 4` байт. `mmap` нет. Пока экран занят zserver, `write` возвращает `EBUSY`, поэтому запускайте программу из tty.
