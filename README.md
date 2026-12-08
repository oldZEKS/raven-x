# RavenX (v2) — Compact Native C11 Windows 11 x64 X Client

Single-executable, phone-width Windows 11 X client built in C11 on [Raven](https://github.com/oscar-soirey/Raven) (Win32 + Vulkan), with **1-click cURL session import**, **Data Saver ("Load image")**, **automatic `ondemand.s` transaction ID bootstrapping**, and local **SQLite WAL** caching.

## 1. Build (One-Time)

1. Download the SQLite amalgamation (`sqlite3.c` and `sqlite3.h`) from [sqlite.org/download.html](https://www.sqlite.org/download.html) into `third_party/sqlite/`.
2. Open **Developer PowerShell for VS 2022** here and run:
   ```bat
   .\build.bat
   ```
   Output: `build\Release\raven_x.exe`.

## 2. One-Click Import from Your Open Chrome Session

No manual cookie hunting or editing JSON files:

1. In Chrome DevTools (`F12` → **Network** → filter `graphql`), right-click **HomeTimeline** → **Copy** → **Copy as cURL (bash)**.
2. Launch `build\Release\raven_x.exe` and click **Paste cURL** in the top bar.

RavenX reads your clipboard, extracts `auth_token`, `ct0`, the Bearer token, and the `HomeTimeline` query ID in one step, encrypts the session with **Windows DPAPI** (`%LOCALAPPDATA%\RavenX\session.bin`), auto-discovers the remaining query IDs (`HomeLatestTimeline`, `UserByScreenName`, `TweetDetail`) from `x.com`'s JS bundle, and syncs your timeline.

(CLI fallback: `raven_x.exe --import-curl-file copied_curl.txt`)

## Features in v2

- **Compact 430×860 vertical layout** with bottom navigation (`Home`, `Search`, `Notifications`, `Profile`) and `For you` / `Following` tabs.
- **Data Saver mode (ON by default)**: Photos render as a lightweight `"Load image"` button and only download/decode on click, then stay cached permanently in `%LOCALAPPDATA%\RavenX\media\`.
- **Automatic `x-client-transaction-id` bootstrapper** (`src/tx_id.c`): Fetches `x.com` verification metadata + `ondemand.s` key material and caches it for 6 hours.
- **Zero-idle CPU**: Sleeps inside `Rwait_frame(-1.0)` when you aren't scrolling or syncing.
