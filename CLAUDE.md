# ClaudeGoproController — working notes for Claude

ESP32-S3 GoPro controller monorepo. This file is the canonical "how to run things
here" reference so we don't rediscover the environment every session.

## Shell: PowerShell only

- Use **PowerShell** for every command. Use **native Windows paths**
  (`C:\esp\...`, `apps\wired\...`).
- **Never** use git-bash (`/c/Users/...`) or WSL (`/mnt/c/...`) path translations.
  They resolve differently, break on this repo, and cause a fresh permission
  prompt every time. (Bash is fine for read-only text wrangling on log files —
  grep/awk — but not for builds, flashing, or anything path-sensitive.)

## Layout: three separate ESP-IDF projects

Each app under `apps/` is its **own** IDF project (own `CMakeLists.txt` +
`sdkconfig`). A bare `idf.py build` only works from inside one of them — so don't
`cd` into app dirs and run idf.py by hand. Use the wrapper instead.

| App dir         | Variant   | What it is                          |
|-----------------|-----------|-------------------------------------|
| `apps/wireless` | wireless  | Hero RC over WiFi/BLE (default)     |
| `apps/wired`    | wired     | USB-host GoPro control              |
| `apps/recovery` | recovery  | Variant-agnostic recovery image     |

Shared code lives in top-level `components/`; per-app code in `apps/<x>/components/`.

## Build / flash / monitor: always via `.\dev.ps1` from the repo root

```powershell
.\dev.ps1 -Product wired build        # build only
.\dev.ps1 -Product wireless flash     # build + OTA-flash
.\dev.ps1 -Product wired flash-usb    # build + USB-flash
.\dev.ps1 monitor                     # serial monitor (wireless default)
.\dev.ps1 -App recovery flash-usb     # recovery image over USB
```

`dev.ps1` **auto-sources the IDF environment** (`Ensure-IdfEnv`): if `idf.py`
isn't on PATH it sources `C:\esp\v6.1.1\esp-idf\export.ps1` for you. Override the
location with `$env:IDF_EXPORT_PS1` if IDF moves. This is why a fresh shell can
build with zero setup — don't manually source export.ps1 before calling dev.ps1.

If you ever need a raw `idf.py` outside the wrapper, source the env first:
`& 'C:\esp\v6.1.1\esp-idf\export.ps1'`.

## Host-side unit tests (no hardware)

Native gcc/cmake/ninja Unity tests live in `tests/host`. Run them with:

```powershell
.\dev.ps1 host-test
```

This `host-test` command prepends the native toolchain (scoop-installed
`gcc`, `cmake`, `ninja`) to PATH, configures with the Ninja generator, builds,
and runs CTest — all independent of the ESP-IDF build. **Don't source the IDF
env for host tests:** IDF puts the xtensa *cross*-compiler ahead on PATH, which
can't link a runnable host binary.

Toolchain is installed once via `scoop install gcc cmake ninja` (user-space, on
the persistent PATH for both PowerShell and Git Bash). The raw recipe still
works if you prefer it:

```powershell
cmake -S tests\host -B tests\host\build -G Ninja
cmake --build tests\host\build
ctest --test-dir tests\host\build --output-on-failure
```

## Permissions

Broad, reusable allow-rules live in committed `.claude/settings.json`. Keep new
rules there as **wildcards** (`PowerShell(git *)`), not exact one-off commands —
exact entries never match the next invocation and just bloat the file.
