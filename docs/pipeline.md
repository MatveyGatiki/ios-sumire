
# Конвейер сборки образа для sumire (от исходников до boot.img)

Проверено 2026-12-01. Всё, кроме сборки ядра, выполняется на Windows.

## 1. Ядро (в VM с macOS)

```sh
# CLT 10.2 (clang 10.0.1) + SDK 10.14 распакованы в ~/clt10, шимы migcom/ctf в ~/bin
OLD=$HOME/clt10/root/Library/Developer/CommandLineTools/usr/bin
SDK=$HOME/clt10/sdkroot/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk
cd ~/xnu-work/xnu
make SDKROOT="$SDK" SDKVERSION=10.14 HOST_OS_VERSION=10.14 HOST_SDKROOT="$SDK" \
     ARCH_CONFIGS=ARM64 KERNEL_CONFIGS=DEVELOPMENT MACHINE_CONFIGS=MSM8994
# результат: BUILD/obj/DEVELOPMENT_ARM64_MSM8994/kernel.development.msm8994 (11 119 472 байта)
```

## 2. ADT (на хосте, Python — dev-скрипт)

```sh
python3 device/adt/mkadt_sumire.py adt-sumire.bin
# sumire: PHYS_BASE 0x20200000 (= ramoops 0x1FE00000 + 2 МБ), MEM_SIZE 0x9fe00000 (до 0xC0000000)
```

## 3. Payload `OP2XNU01` (на хосте)

```sh
python3 device/payload/mkpayload.py kernel.development.msm8994 adt-sumire.bin payload.bin --cmdline "debug=0x144 serial=3"
# 11 111 216 байт, entry 0xfffffff0071180f8, virt_base 0xfffffff007000000
```

## 4. Шим (на хосте, arm64 gcc)

```sh
aarch64-none-elf-gcc -O2 -ffreestanding -nostdlib -fno-pic -mstrict-align \
  -fno-stack-protector -mgeneral-regs-only -DRAMOOPS_CONSOLE=0x1FE00000UL -c main.c
# все файлы шима, затем ld -T shim.ld, objcopy -O binary -> shim.bin (31 064 байта)
```

## 5. Образ

Два варианта:

**a) `ANDROID!` для `fastboot boot`** — kernel = gzip(шим) + настоящий DTB, ramdisk = payload:

```sh
sumboot pack kernel.bin boot-sumire-payload.img --ramdisk payload.bin \
  --base 0x0 --kernel-offset 0x8000 --tags-offset 0x1e00000 --page-size 4096
# затем выставить ramdisk_addr = 0x02000000, second_addr = 0x00f00000
```

**b) Sony ELF для прошивки в `boot`** — сегменты как у стокового образа:

```sh
sumelf make shim.bin sumire.dtb sumire-payload.elf --ramdisk payload.bin
# kernel @0x80000, ramdisk @0x2000000, dtb @0x1e00000
```

## Состояние

Оба образа собраны (11,3 МБ). Не проверены на телефоне: аппарат разряжен, и в его разделе `boot`
сейчас лежит тестовый стенд, а не сток. Перед тестом — восстановить стоковый `boot`, иначе Android не стартует.
