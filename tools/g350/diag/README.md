# G350 diagnostics

Исходники и скрипты, которыми снимались измерения на устройстве. Собраны здесь, чтобы продолжение
работы не зависело от `/tmp` (на консоли `/tmp` — tmpfs и очищается при перезагрузке).

## Утилиты для устройства (aarch64)

Сборка (в WSL, sysroot из `docs/G350_PORT.md`):

```sh
clang-20 --target=aarch64-linux-gnu --sysroot=/opt/gtav-sysroot \
  -I$PWD/rexglue-sdk/out/install/linux-arm64/include -O2 FILE.c -o FILE -ldl
scp FILE root@169.254.170.2:/tmp/ && ssh root@169.254.170.2 "chmod +x /tmp/FILE; /tmp/FILE"
```

| Файл | Что делает |
|---|---|
| `vkenum.c` | печатает расширения/фичи/хипы Mali (нашёл `VK_EXT_external_memory_host`, `bufferDeviceAddress=1`, `sparseResidencyBuffer=0`) |
| `vextmem.c` | импорт host-указателя как `VkBuffer` (allocate + bind) |
| `vextmem2.c` | проверка, что GPU читает импортированную память (копирование + сверка) |
| `vextmem3.c` | когерентность: запись CPU **после** импорта, 8 МБ, 3 раунда |
| `vextmem4.c` | импорт 512 МБ: сколько RSS/памяти закрепляется, ленивость |
| `vextmem5.c` | детальный тест кэш-когерентности (сколько байт GPU видит устаревшими) |
| `vextmem6.c` | `dc cvac` в userspace: очистка кэша делает данные видимыми GPU |
| `guestpager.c` | `MADV_PAGEOUT` гостевой памяти процесса каждые N секунд |
| `guestpager2.c` | вариант пейджера (см. заголовок файла) |

## Скрипты прогонов (консоль)

Копировать в `/tmp` и запускать `sh /tmp/NAME.sh` (после `setup_swap.sh`):

| Скрипт | Назначение |
|---|---|
| `setup_swap.sh` | zram + swapfile + sysctl |
| `run_focus.sh` | запуск порта, focus/fullscreen окна |
| `go_best.sh` | baseline-прогон с мониторингом |
| `go_mem.sh` | baseline + настройка памяти (рабочая конфигурация) |
| `go_trace.sh` | + `GTAV_TRACE_DRAWS`, `--log_flush_interval=1` |
| `go_skip.sh` | + `GTAV_TRACE_ENTRY`, `GTAV_NATIVE_SKIP_PS=43AF6859173C0770` |
| `go_nomsaa.sh` | + `GTAV_NATIVE_NO_MSAA=1` |
| `dtcheck.sh` | свойства device-tree GPU (dma-coherent и т.п.) |

Пути `/storage/roms/ports/gtav-g350` и IP `169.254.170.2` — из текущего стенда; при смене
окружения поправить в скриптах.
