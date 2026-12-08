<p align="center">
  <img src="app/assets/icon0.png" width="128" alt="Panda PS4 Hub">
</p>

<h1 align="center">Panda PS4 Hub</h1>

<p align="center">
  <b>Каталог, загрузка и установка игр в одном homebrew-приложении для PS4 с GoldHEN.</b><br>
  Компьютер, флешки и сторонние загрузчики не нужны. Бесплатно, без рекламы и телеметрии. Открытый исходный код.
</p>

<p align="center">
  <a href="https://github.com/pandaprojectapp/panda-ps4-hub/releases/latest"><img src="https://img.shields.io/github/v/release/pandaprojectapp/panda-ps4-hub?label=%D0%B2%D0%B5%D1%80%D1%81%D0%B8%D1%8F&color=00b4d8" alt="Версия"></a>
  <img src="https://img.shields.io/badge/PS4-GoldHEN-003791?logo=playstation" alt="PS4 GoldHEN">
  <img src="https://img.shields.io/badge/%D1%8F%D0%B7%D1%8B%D0%BA-C11-555555" alt="C11">
  <a href="LICENSE"><img src="https://img.shields.io/badge/%D0%BB%D0%B8%D1%86%D0%B5%D0%BD%D0%B7%D0%B8%D1%8F-MIT-green" alt="MIT"></a>
  <img src="https://img.shields.io/badge/%D1%81%D0%B4%D0%B5%D0%BB%D0%B0%D0%BD%D0%BE%20%D1%81-Claude%20Code-d97757" alt="Сделано с Claude Code">
</p>

<p align="center">
  <img src="docs/images/01-catalog.png" width="49%" alt="Каталог с категориями">
  <img src="docs/images/02-game-card.png" width="49%" alt="Карточка игры">
</p>

---

> [!WARNING]
> Приложение работает только на PS4 со взломом GoldHEN. Игры качаются из сторонних раздач — за то, что вы скачиваете и устанавливаете, отвечаете вы сами.

## Что это

Приложение запускается прямо на консоли. Выбираете игру, жмёте «Скачать и установить» — дальше оно всё делает само: подбирает файлы под вашу прошивку, качает их встроенным торрент-клиентом, ставит игру, патч и DLC и удаляет скачанное.

> 🤖 **Приложение создано с помощью [Claude Code](https://claude.com/claude-code)** — ИИ-ассистента для программирования от Anthropic. Код, тесты на реальной консоли и эта страница сделаны в диалоге человека и ИИ.

## Возможности

### 🎮 Каталог
- Страницы с номерами (L2 / R2), переход на нужную страницу.
- Категории: Новинки, Популярные, По рейтингу, По алфавиту, PS4 VR, На русском и жанры — экшен, RPG, шутеры, гонки, хоррор и другие.
- **«Хочу поиграть»** — свой список игр на потом.
- Поиск через системную клавиатуру PS4.
- Карточка игры: версия, нужное место, описание, скриншоты на весь экран.

### 📥 Загрузка и установка
- Автоподбор файлов под прошивку: подходящая версия игры (оригинал или бэкпорт), свежий совместимый патч, DLC.
- Русская озвучка: если в раздаче есть патч с озвучкой, приложение спросит, какой ставить.
- Свой торрент-клиент: DHT, PeX, uTP, UPnP; 30–40 МБ/с на внутреннюю память. Качаются только нужные файлы.
- Пауза, очередь, докачка после перезапуска без перепроверки, раздача после загрузки.
- Загрузка на внутреннюю память, USB-диск или прямо на компьютер / NAS.
- Установка сама, без компьютера; понятные ошибки — приложение пишет причину и что сделать.

### 🗂 Файлы и хранилища
- Раздел «Файлы»: консоль, USB и до четырёх сетевых хранилищ (SMB / NFS) — копирование, перенос, удаление, установка PKG.
- «Найти сервер в сети» — сама находит компьютеры и NAS с общими папками.
- Подготовка USB-диска (exFAT) прямо на консоли.
- Раздел «Установлено»: игры с размером и удаление.

### 🔄 Обновления
- Настройки → «Обновление приложения»: новая версия скачивается прямо на консоль из [релизов](https://github.com/pandaprojectapp/panda-ps4-hub/releases) и проверяется по контрольной сумме. Ставится вручную: меню GoldHEN → Package Installer.

<p align="center">
  <img src="docs/images/03-wishlist.png" width="49%" alt="Хочу поиграть">
  <img src="docs/images/04-settings.png" width="49%" alt="Настройки и обновление">
</p>

## Требования

- PS4 с GoldHEN (проверено на прошивке 9.00, запускается и на 12.02).
- Интернет на консоли.
- Включённый BinLoader: **GoldHEN → Server Settings → Enable BinLoader Server** (в некоторых версиях — Enable Payloader Server). Через него приложение запускает установщик пакетов.
- Свободное место: при загрузке на консоль — примерно 2 размера игры, при загрузке на USB или NAS — 1 размер.

## Установка

1. Скачайте `PandaPS4Hub-X.Y.pkg` из [последнего релиза](https://github.com/pandaprojectapp/panda-ps4-hub/releases/latest).
2. Скопируйте его на консоль (FTP или флешка) и установите: меню GoldHEN → Package Installer или Debug Settings → Package Installer.
3. Запустите **Panda PS4 Hub** с главного экрана.

Дальше обновляться можно из самого приложения: Настройки → «Обновление приложения». Новая версия ставится поверх старой, настройки и загрузки сохраняются.

Подробно об управлении, настройках и частых вопросах — в [руководстве](docs/РУКОВОДСТВО.md). Что нового — в [CHANGELOG](docs/CHANGELOG.md). Обсуждение — тема на 4PDA.

## Как это устроено

- **C11 + SDL2**, сборка — [OpenOrbis PS4 Toolchain](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain) и LLVM, TLS — mbedTLS 2.28.
- Каталог — разбор HTML сайта love-games1.net, жанры — снимок каталога в `app/assets/genres.tsv`.
- Установка — через payload Remote Package Installer: PS4 сама забирает PKG у приложения по `127.0.0.1:8787`.
- Доступ к USB и системным папкам — короткими окнами GoldHEN SDK. Фоновых служб нет: всё работает, пока открыто приложение.
- DNS — сначала DNS консоли (роутера или провайдера), запасные — Яндекс и Cloudflare.

Устройство кода, правила платформы и подводные камни — в [AI_PROMPT.md](AI_PROMPT.md) и [docs/STATE.md](docs/STATE.md).

## Сборка из исходников

Нужны OpenOrbis Toolchain 0.5.3, LLVM 15+ (clang, ld.lld) и исходники mbedTLS 2.28.

```bash
git clone https://github.com/pandaprojectapp/panda-ps4-hub
cd panda-ps4-hub/app
OO_PS4_TOOLCHAIN=~/ps4-dev/toolchain LLVM_DIR=~/ps4-dev/llvm/bin MBEDTLS_DIR=~/ps4-dev/mbedtls-2.28.10 ./build.sh
```

Пакет появится в `app/build/IV0000-BREW00201_00-PS4HUB0000000000.pkg`. Под Linux есть готовое окружение: `tools/Dockerfile.ps4`.

Тесты, которые собираются на компьютере: `sh app/tests/plan_test.sh` (подбор файлов), `sh app/tests/bugs_test.sh`, `sh app/tests/catalog_features_test.sh`.

## Доработать под себя с помощью ИИ

Откройте папку проекта в Claude Code (или другом ИИ-ассистенте для кода) и начните с [AI_PROMPT.md](AI_PROMPT.md): там устройство проекта, правила платформы PS4 и как выпускать версии. Допишите в конце свою задачу.

## Благодарности

- **Rick Sanchez** — страницы каталога, жанры, «Хочу поиграть» и исправления в версии 3.0.
- DeepSeek — первая основа, с которой всё началось.
- [OpenOrbis](https://github.com/OpenOrbis) — тулчейн; [GoldHEN](https://github.com/GoldHEN) — SDK; Remote Package Installer (flatz) — установка пакетов.
- [libsmb2](https://github.com/sahlberg/libsmb2) и [libnfs](https://github.com/sahlberg/libnfs) (Ronnie Sahlberg, LGPL-2.1) — сетевые хранилища, исходники и лицензии в `app/third_party/`.
- mbedTLS (Apache-2.0), SDL2 (zlib), stb (public domain), шрифт DejaVu Sans.

## Отказ от ответственности

Проект не связан с Sony Interactive Entertainment. Приложение не содержит игр и не раздаёт их само — оно показывает каталог стороннего сайта и качает раздачи, которые выбирает пользователь. Используйте на свой риск и соблюдайте законы своей страны.

## Лицензия

Код проекта — [MIT](LICENSE). Сторонние библиотеки — под своими лицензиями (см. «Благодарности»).
