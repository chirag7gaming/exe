# EXE Engine 🐟

Run small 32-bit Windows `.exe` programs on Android, using our own engine.
The app uses **no Wine, Box86 or PRoot**.

By **Fish Gang Co.** (Chirag)· Zero ads. Forever free. Made in India.

> **Early and experimental.** Only a small part of the Windows API is implemented, so many `.exe` files will not run.

## Features

- Own PE loader and x86 interpreter in C, with x87 floating point
- XP-style desktop with program icons, a taskbar and a console window
- Windows with push buttons and labels
- Message boxes shown as Android dialogs
- `C:` sandbox with **Allow / Ask / Block** for file access
- Choice of `C:` location: app private, `Android/data`, `Download` or `EXE Engine`
- My Computer, a built-in Notepad and a per-run **Report**
- `.exe` files can open Notepad, HTML Viewer and web links

## Using it

1. Install the APK from **Releases** (Android 8.1 or newer).
2. Tap **Import** and pick a 32-bit `.exe`.
3. Tap its icon to run it.

If a program stops, **Report** shows why.

## Not supported yet

- 64-bit and .NET programs
- Text boxes, checkboxes, menus, custom drawing and keyboard messages
- Multiple threads
- Most of the Windows API and much of the C runtime

## Building

The APK is built by [Codemagic](https://codemagic.io) with the **EXE Engine APK** workflow in `codemagic.yaml`.

The engine also runs on its own in Termux, for console programs:

```sh
pkg install clang
clang -O2 -D_GNU_SOURCE app_engine.c -o engine -lm
./engine program.exe
./engine --files=ask program.exe
```

## How it works

| Part | Job |
|---|---|
| `app_engine.c` | Loads the `.exe`, runs its x86 instructions and answers its Windows calls |
| `MainActivity.java` | Draws the desktop, windows and dialogs |

The two talk over the engine’s input and output streams.

The rule for every Windows call: **do it properly, or say no.**

## Safety

The sandbox has not been security tested. It is not a security boundary, so run only programs you trust. Choosing `Download` as `C:` lets a program read and overwrite files there.

## Reporting a problem

Open an issue with the **Report** screen’s text and, if you are allowed to share it, the `.exe` or its source.
