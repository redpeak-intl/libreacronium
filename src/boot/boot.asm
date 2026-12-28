; Устанавливаем разрядность 32 бита
bits 32

; Начало секции кода
section .text
        ; Заголовок Multiboot для загрузки GRUB
        align 4                     ; Выравнивание по 4 байта
        dd 0x1BADB002              ; Магическое число Multiboot
%ifdef GFX
        dd 0x06                    ; mem_* + видеорежим
        dd - (0x1BADB002 + 0x06)
        times 5 dd 0               ; поля AOUT-kludge (не используются)
        dd 0, 1024, 768, 32        ; линейный framebuffer 1024x768x32
%else
        dd 0x02                    ; Флаги: запросить информацию о памяти (mem_*)
        dd - (0x1BADB002 + 0x02)   ; Контрольная сумма (магическое + флаги + сумма = 0)
%endif

; Объявляем точку входа start глобальной
global start
; Объявляем внешнюю функцию kmain, которая находится в коде на C
extern kmain

; Метка начала программы
start:
  ; Запрещаем прерывания
  cli
  ; Своя GDT: GRUB оставляет код в селекторе 0x10, а IDT ждёт 0x08
  lgdt [gdt_ptr]
  jmp 0x08:.flush
.flush:
  mov cx, 0x10
  mov ds, cx
  mov es, cx
  mov fs, cx
  mov gs, cx
  mov ss, cx
  ; Устанавливаем указатель стека на выделенную область
  mov esp, stack_space
  ; Передаем kmain(magic, mbi_addr): eax — магия Multiboot, ebx — адрес MBI
  push ebx                    ; Второй аргумент — адрес Multiboot Info
  push eax                    ; Первый аргумент — магическое число загрузчика
  ; Вызываем основную функцию ядра на C
  call kmain
  ; Останавливаем процессор (если kmain вернет управление)
  hlt

section .rodata
align 8
gdt:
  dq 0
  dq 0x00CF9A000000FFFF   ; 0x08: код, 0..4 GiB
  dq 0x00CF92000000FFFF   ; 0x10: данные, 0..4 GiB
gdt_ptr:
  dw gdt_ptr - gdt - 1
  dd gdt

; Секция неинициализированных данных
section .bss
; Резервируем 8192 байт (8KB) для стека
resb 8192
; Метка, указывающая на начало стека
stack_space: