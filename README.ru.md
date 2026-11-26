<p align="center">
  <img src="exteraSwitch/logo.jpg" width="180" alt="Логотип exteraSwitch" />
</p>

<h1 align="center">exteraSwitch</h1>

<p align="center">
  <b>Экспериментальный форк и нативный C++/SDL2 порт <a href="https://github.com/exteraSquad/exteraGram">exteraGram</a> для Nintendo Switch (Horizon OS)</b><br/>
  <sub><b>Статус: ПРЕ-ПРЕ-АЛЬФА (`v0.0.1-pre-alpha`)</b> — ранняя тестовая версия, многого ещё нет, возможны баги.</sub>
</p>

<p align="center">
  <a href="README.md">English</a> | <b>Русский</b>
</p>

---

## ⚠️ Внимание: Пре-Пре-Альфа

**exteraSwitch** — это очень ранняя **Pre-Pre-Alpha** версия нативного homebrew-клиента `.nro`, созданная как форк `exteraGram` (использует TL-схему Layer 233, SRP 2FA, встроенный пак эмодзи `EPK3` и часть настроек/тем из exteraGram). Клиент активно дорабатывается и пока далёк от полноценного релиза.

---

## ✅ Что уже работает

- **Нативный MTProto 2.0 клиент (`libnx` + `mbedtls`):**
  - Handshake Диффи–Хеллмана (`RSA_PAD`), `auth.sendCode`, `auth.signIn` и **облачный пароль 2FA (SRP)**.
  - Сохранение сессии на SD-карту (`sdmc:/switch/exteraSwitch/session.dat`).
- **Чаты, группы и каналы:**
  - Загрузка списка диалогов (`messages.getDialogs`) и истории (`messages.getHistory`) с вкладками (**All**, **DMs**, **Groups**, **Channels**).
  - Отправка текстовых сообщений (`messages.sendMessage`).
- **Медиа, эмодзи и потоковое видео:**
  - Аватарки, фото и WebP-стикеры (`SDL2_image` + авто-переключение между DC через `auth.exportAuthorization` / `upload.getFile`, кэш в `sdmc:/switch/exteraSwitch/cache/`).
  - Полноэкранный просмотр фотографий (тап или `[A]`).
  - **Потоковый видеоплеер без сохранения на SD-карту** (`FFmpeg` с кастомным `AVIOContext` и фоновым потоком предзагрузки в RAM), пауза, звук, перемотка `-5s / +5s` и тач-ползунок.
  - Встроенные цветные **эмодзи из exteraGram (`EPK3`)** прямо внутри `.nro`.
- **Профиль (`[ZR]`) и настройки exteraGram / Telegram (`[Y]`):**
  - Темы (`ExteraDark`, `OLED Black`, `Telegram Day`), форма аватарок (`Circle`, `Squircle`, `Square`), секунды во времени, скрытие номера телефона, показ ID и DC (Telegram/Bot API), фильтр Zalgo, компактный режим, лимит истории.
  - Просмотр и редактирование профиля (имя, фамилия, био, `@username`), настройки приватности, выход из аккаунта.
- **Сенсорное управление и русская клавиатура:**
  - Свайпы пальцем для прокрутки чатов, сообщений, настроек и логов, нажатия по всем кнопкам и пузырям + управление с Joy-Con.
  - Встроенная экранная клавиатура **RU (ЙЦУКЕН) / EN (QWERTY)** (`[Y]` меняет язык, `[ZL]` переключает на системную клавиатуру Switch).
- **Прокси и логирование:**
  - Настройка **SOCKS5 / SOCKS5H (Remote DNS) / HTTP** прокси в `[Y] Prefs -> 3. Proxy & Bypass` (по умолчанию отключён, прямой DC2 `149.154.167.50:443`).
  - Встроенный просмотр логов (`[L] Logs`) и запись в `sdmc:/switch/exteraSwitch/exteraSwitch.log`.

---

## ❌ Что ещё НЕ реализовано

Так как это **пре-пре-альфа**, многие базовые функции Telegram / exteraGram **пока отсутствуют**:

- **Поиск:** нет глобального поиска и поиска внутри чатов/каналов.
- **Подписка на каналы и вступление в группы:** нет вступления по `@username` / invite-ссылкам, подписки/отписки от каналов.
- **Отображение ответов (Replies):** не показываются цитаты/превью сообщений, на которые ответили (`reply_to`), и нет ответа на конкретное сообщение.
- **Комментарии в каналах:** не поддерживаются ветки комментариев под постами каналов.
- **Реакции:** не отображаются и не отправляются реакции на сообщения.
- **Обновление в реальном времени (Push-апдейты):** новые сообщения не прилетают мгновенно в фоне — нужно нажимать `[R] Sync` или переключать чат.
- **Прочее:**
  - Пересылка, редактирование и удаление сообщений
  - Закрепы, опросы, превью ссылок / Instant View
  - Отправка фото/файлов, запись и воспроизведение голосовых сообщений / кружочков
  - Анимированные `.tgs` (Lottie) стикеры
  - Мультиаккаунт, секретные чаты, звонки, архив

---

## 🚀 Установка и первый запуск

1. Скачайте `exteraSwitch.nro` из раздела [Releases](../../releases).
2. Скопируйте файл на SD-карту Nintendo Switch:
   ```text
   sdmc:/switch/exteraSwitch/exteraSwitch.nro
   ```
3. Запустите **exteraSwitch** из Homebrew Menu (для видео желателен режим полного доступа к RAM через удержание `R` при запуске игры).
4. Нажмите `[ZL]` (**Auth**):
   - Получите личные `api_id` и `api_hash` на [my.telegram.org](https://my.telegram.org).
   - Укажите **API ID**, **API Hash** и **номер телефона** (`+...`).
   - При необходимости настройте прокси (**SOCKS5 / SOCKS5H / HTTP**) во вкладке `[Y] Prefs -> 3. Proxy & Bypass`.
   - Нажмите **Send Code**, введите код из Telegram/SMS и выберите **Sign In** (при наличии облачного пароля введите 2FA-пароль).

---

## 🛠 Сборка из исходников (devkitPro / devkitA64)

Установите пакеты через `dkp-pacman`:

```bash
pacman -S switch-dev switch-sdl2 switch-sdl2_ttf switch-sdl2_image switch-libwebp switch-libjpeg-turbo switch-curl switch-mbedtls switch-zlib switch-ffmpeg switch-dav1d switch-libass switch-libfribidi
```

Сборка `.nro`:

```bash
cd exteraSwitch
make clean && make -j4
```

При обновлении исходников `exteraGram` можно перегенерировать TL-схему Layer 233 и таблицу эмодзи:

```bash
python gen_tl_schema.py
python gen_emoji_table.py
```

---

## 📜 Лицензия и благодарности

- Форк проекта **[exteraGram](https://github.com/exteraSquad/exteraGram)** (лицензия GNU GPL v2+ — см. [LICENSE](LICENSE)).
- Использует `libnx`, `SDL2`, `SDL2_ttf`, `SDL2_image`, `mbedtls`, `FFmpeg`, `libwebp` и `zlib`.
