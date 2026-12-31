# Сеть (`net/`)

Стек lwIP с потоком `tcpip_thread`, карта e1000, адрес по DHCP. `net_init()` вызывается после `sched_init()`.

- `http_get()` — HTTP/1.0 GET **без TLS**; ответ вместе с заголовками пишется в буфер. Программам доступен через `SYS_HTTP_GET`.
- `ifconfig` и `netstat` показывают состояние.
- `net/wifi/wpa.c` — криптография и supplicant WPA2-PSK. При загрузке выполняется самопроверка; это не драйвер Wi-Fi.
