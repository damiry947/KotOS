# AGENTS.md — проект KotOS

Короткий контекст: только то, что экономит время и не выводится из кода.

## Что это
- KotOS — своя ОС: 32-битное x86-ядро (Multiboot) + экспериментальное x64-ядро, загрузочный ISO.
- Репозиторий: `git@github.com:damiry947/KotOS.git`, ветка `main`. Теги: `v2.0` (до сети), `v2.1` (сеть).

## Сборка и запуск
- `make -C kernel` — ядро `kernel/kernel.elf` (`gcc -m32`, `-ffreestanding`).
- `make iso` — `kotos.iso` (`grub-mkrescue`/`xorriso`); ISO и `iso/boot/*.elf` в git не входят.
- Headless-прогон:
  ```sh
  qemu-system-x86_64 -kernel kernel/kernel.elf -append "gui=0" -m 128 \
    -display none -serial file:/tmp/gigatool/s.log \
    -monitor unix:/tmp/gigatool/mon.sock,server,nowait -nic user,model=e1000
  ```
  Ввод — `sendkey`, экран — `screendump` через монитор. `mouse_move` в мониторе — **относительное** смещение, не координаты.

## Где что
- `kernel/main.c` — шелл, установщик, GUI, команды `fat/fls/fcat/fput/net/wget/bpage/dhcp/netdebug`.
- `kernel/net.c`, `net.h` — e1000 и RTL8139 (PCI, MMIO, DMA), ARP, IPv4/ICMP, TCP-клиент, HTTP GET, DHCP.
- `kernel/ata.c`, `fat32.c`, `types.h` — порт ByteOS, см. `THIRD_PARTY.md`.
- `kernel64/payload/kmain64.c` — x64-ядро и его GUI.
- `iso/boot/grub/grub.cfg` — меню (gfxterm + unicode.pf2).

## Правила
- Версия живёт в четырёх местах: `KOTOS_VERSION` и сплэш в `kernel/main.c`, `README.md`, `iso/boot/grub/grub.cfg` — менять вместе, затем `make iso`.
- Сеть проверять в QEMU с `-nic user,model=e1000` и `model=rtl8139`; HTTP — `python3 -m http.server 8000` и `wget`/`bpage` в шелле.
- Код ByteOS — только с атрибуцией (GPL-3.0); doom/font/медиа из ByteOS не брать.
- Коммиты и теги — по просьбе; force-push только с явного разрешения.

## Подводные камни (проверено)
- RTL8139: в CAPR писать `rx_off - 16`; QEMU при чтении прибавляет `0x10`.
- RTL8139: передача идёт по `currTxDesc`, поэтому использовать 4 дескриптора по кругу.
- e1000: после включения RX ждать ~1 с (`flush_queue_timer`), иначе пакеты отбрасываются.
- DHCP: magic cookie — `0x63`, а не десятичное `63`.
- `putu` печатает десятичное: `CR=12` — это `0x0C`.
