<p align="center">
  <img src="exteraSwitch/logo.jpg" width="180" alt="exteraSwitch Logo" />
</p>

<h1 align="center">exteraSwitch</h1>

<p align="center">
  <b>Experimental Nintendo Switch (Horizon OS) fork &amp; native C++/SDL2 port of <a href="https://github.com/exteraSquad/exteraGram">exteraGram</a></b><br/>
  <sub><b>Status: PRE-PRE-ALPHA (`v0.0.2`)</b> — Expect rough edges, missing features, and active refactoring.</sub>
</p>

<p align="center">
  <b>English</b> | <a href="README.ru.md">Русский</a>
</p>

---

## ⚠️ Pre-Pre-Alpha Warning

**exteraSwitch** is an early **Pre-Pre-Alpha** homebrew `.nro` client built on top of `exteraGram` (MTProto Layer 233 schema, SRP 2FA math, `EPK3` emoji pack, and exteraGram UI/chat tweaks). It is **NOT** feature-complete yet and is intended for testing, experimentation, and further development.

---

## 🆕 v0.0.2 Changelog

- **Message Actions menu** (in message focus mode press `X`, or tap a text bubble): **Reply**, **Edit**, **React / remove reaction**, **Delete**.
- **Editing your own messages** (`messages.editMessage`).
- **Deleting messages** (`messages.deleteMessages`).
- **Reply headers:** quoted message previews (`reply_to`) are rendered in bubbles.
- **Reactions (experimental):**
  - Reaction counters are shown under messages.
  - The picker is built from the reactions actually allowed in the chat/channel (`channels.getFullChannel` / `messages.getFullChat` → `available_reactions`), with pagination (`1/…`).
  - Setting and removing a reaction uses `messages.sendReaction` (`reactionEmoji`); removing sends an empty reaction set.
  - The picker shows **text labels + numbers** instead of emoji glyphs, because the Switch shared font cannot render color emoji (they appeared as empty squares before).
- Version bumped to **0.0.2**.

### ⚠️ Known issues in 0.0.2

- **Replies: sending a reply does NOT work yet.** The reply target is selected in the UI and the quoted header is drawn, but the reply is not delivered as a reply by Telegram. Treat this feature as non-working.
- **Reactions: sending may not work in all chats.** Some peers still return `REACTION_INVALID`, and the local counter may not refresh until the chat is reloaded.
- Reaction counters/lists are updated locally after sending; there is no real-time reaction update from the server yet.

---

## ✅ What Works Right Now (Implemented)

- **Native MTProto 2.0 Client (`libnx` + `mbedtls`):**
  - Diffie-Hellman key exchange (`RSA_PAD`), `auth.sendCode`, `auth.signIn`, and **2FA Cloud Password (SRP)** (`account.getPassword` / `auth.checkPassword`).
  - Session persistence (`sdmc:/switch/exteraSwitch/session.dat`).
- **Chats, Groups & Channels:**
  - Syncs dialogs (`messages.getDialogs`) and message history (`messages.getHistory`) with folder tabs (**All**, **DMs**, **Groups**, **Channels**).
  - Sending text messages (`messages.sendMessage`).
  - Message Actions menu: edit your own messages, delete messages, react to messages.
  - Reply-to headers are displayed in bubbles (sending replies is **not working yet**, see Known issues).
- **Media, Emoji & Streaming Video:**
  - Displays avatars, photos, and WebP stickers (`SDL2_image` + multi-DC `auth.exportAuthorization` / `upload.getFile` cached under `sdmc:/switch/exteraSwitch/cache/`).
  - Fullscreen photo viewer (tap or `[A]` on a photo message).
  - **RAM-only streaming video player** (`FFmpeg` custom `AVIOContext` + background prefetch thread, **no video saved to SD card**), with Pause/Play, audio output, `-5s / +5s` skip, and touch seek bar.
  - Inline full-color **exteraGram (`EPK3`) emojis** embedded directly in the `.nro`.
- **exteraGram & Telegram Settings (`[Y]`) & Profile (`[ZR]`):**
  - Themes (`ExteraDark`, `OLED Black`, `Telegram Day`), Avatar Corners (`Circle`, `Squircle`, `Square`), Show Seconds, Hide Phone Number, Show ID & DC (Telegram/Bot API), Zalgo Filter, Compact Mode, Auto-Load Media, History Limit.
  - Telegram profile viewer/editor (First Name, Last Name, Bio, `@username`, Privacy rules, Log Out).
- **Controls & Built-in Keyboard:**
  - Full **Touchscreen** support (vertical swipe scrolling across chats, messages, settings, and logs; tap pills/bubbles/tabs) + **Joy-Con** navigation.
  - Built-in **RU (ЙЦУКЕН) / EN (QWERTY)** on-screen touch/Joy-Con keyboard (`[Y]` switches layout, `[ZL]` switches to Nintendo Switch system keyboard).
- **Optional Proxy & Diagnostics:**
  - Configurable **SOCKS5 / SOCKS5H (Remote DNS) / HTTP** proxy (`[Y] Prefs -> 3. Proxy & Bypass`) — clean default (`OFF`, direct Telegram DC2 `149.154.167.50:443`).
  - Built-in live logs viewer (`[L] Logs`) and file logging (`sdmc:/switch/exteraSwitch/exteraSwitch.log`).

---

## ❌ Not Implemented Yet (Missing Features)

Because this is a **Pre-Pre-Alpha** build, many core Telegram / exteraGram features are **NOT implemented yet**, including:

- **Search:** Global search and in-chat message search.
- **Channel Subscriptions / Joining:** Subscribing to channels, joining groups via `@username` or invite links (`t.me/+...`), leaving/muting chats.
- **Message Replies (sending):** Quoted reply headers are displayed, but actually sending a reply to a specific message does **not** work yet.
- **Channel Comments / Discussions:** Opening discussion threads / comment sections under channel posts.
- **Custom emoji reactions:** Only standard emoji reactions are supported; paid/custom emoji reactions are not.
- **Real-time Push Updates:** Automatic background message delivery without pressing `[R] Sync`.
- **Other missing features:**
  - Forwarding messages
  - Pinned messages bar, polls voting, link previews/Instant View
  - Sending photos, videos, files, or recording voice/video notes
  - Playing voice messages / video circles inline, animated `.tgs` (Lottie) stickers
  - Multi-account support, secret chats, voice/video calls, folders sync, chat archiving

---

## 🚀 Installation & First Launch

1. Download `exteraSwitch.nro` from [GitHub Releases](../../releases).
2. Copy `exteraSwitch.nro` to your Switch SD card:
   ```text
   sdmc:/switch/exteraSwitch/exteraSwitch.nro
   ```
3. Launch **exteraSwitch** from the Homebrew Menu (full RAM mode via title override `R + game` is recommended for video streaming).
4. Press `[ZL]` (**Auth**):
   - Obtain your own `api_id` and `api_hash` from [my.telegram.org](https://my.telegram.org).
   - Enter **API ID**, **API Hash**, and your **Phone Number** (`+...`).
   - (Optional) If your network blocks Telegram DCs, configure a **SOCKS5 / SOCKS5H / HTTP** proxy in `[Y] Prefs -> 3. Proxy & Bypass`.
   - Select **Send Code**, enter the code, and click **Sign In** (enter your 2FA Cloud Password if enabled).

### Controls

| Action | Joy-Con | Touch |
| --- | --- | --- |
| Scroll chats / messages | `Up` / `Down` / Right Stick | Vertical swipe |
| Switch chat folder (`All/DMs/Groups/Channels`) | `Left` / `Right` | Tap tab |
| Message focus mode | `-` (Minus) | Tap bubble directly |
| Message Actions (Reply / Edit / React / Delete) | `X` (in focus mode) | Tap a text bubble |
| Open Photo / Stream Video | `A` (in focus mode) | Tap a photo/video bubble |
| Write message (RU/EN keyboard) | `X` | Tap bottom bar |
| Refresh / Sync | `R` | Tap `[R] Sync` |
| Profile / Settings / Auth / Logs | `ZR` / `Y` / `ZL` / `L` | Tap header buttons |
| Video Player: Play/Pause / Seek / Exit | `A` / `Left`/`Right` / `B` | Tap screen / Seek bar / `[B] Close` |

---

## 🛠 Building from Source (devkitPro / devkitA64)

Requirements via `devkitPro` `dkp-pacman`:

```bash
pacman -S switch-dev switch-sdl2 switch-sdl2_ttf switch-sdl2_image switch-libwebp switch-libjpeg-turbo switch-curl switch-mbedtls switch-zlib switch-ffmpeg switch-dav1d switch-libass switch-libfribidi
```

Build `.nro`:

```bash
cd exteraSwitch
make clean && make -j4
```

To regenerate Layer 233 TL schema or EPK3 emoji lookup table from `exteraGram` sources:

```bash
python gen_tl_schema.py
python gen_emoji_table.py
```

---

## 📜 Credits & License

- Forked from **[exteraGram](https://github.com/exteraSquad/exteraGram)** (GNU GPL v2+ — see [LICENSE](LICENSE)).
- Built with `libnx`, `SDL2`, `SDL2_ttf`, `SDL2_image`, `mbedtls`, `FFmpeg`, `libwebp`, and `zlib`.
