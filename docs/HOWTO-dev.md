# Разработка и отладка

## Инструменты (вне проекта)

```
~/ps4-dev/   (или свои пути в OO_PS4_TOOLCHAIN, LLVM_DIR, MBEDTLS_DIR)
  toolchain/      OpenOrbis v0.5.3 (bin/macos)
  llvm/           LLVM 15.0.7 x86_64 (clang, ld.lld)
  mbedtls-2.28.10 исходники mbedTLS
  rpi.bin         payload Remote Package Installer
```

## Сборка

```sh
cd app
./build.sh            # пакет в build/
```

## Установка на консоль

1. В GoldHEN включить BinLoader (Servers).
2. С Mac: `./tools/ps4.sh deploy` — залить пакет.
3. Поставить: меню GoldHEN → Package Installer → /data/pkg/ps4hub.pkg.

## Пульт

```sh
./tools/ps4.sh log            # хвост лога
./tools/ps4.sh crash          # дамп падения с адресами
./tools/ps4.sh shot           # скриншот в /tmp/ps4shot.png
./tools/ps4.sh key down       # up|down|ok|back|refresh|prev|next
```

`shot`/`key` ходят в приложение на `:8787` (только для отладки).

## Адресация

- адрес консоли: `PS4_IP=…` или файл `tools/.ps4ip`
- FTP 2121 (анонимно), Klog 3232, BinLoader 9090, RPI 12800, пульт 8787
- данные приложения: `/data/ps4hub/` (лог, кэш обложек, загрузки)

## Разбор чужих PKG

```sh
PkgTool.Core pkg_extract app.pkg out/
strings -n 6 out/uroot/eboot.bin | grep -i sce
```
