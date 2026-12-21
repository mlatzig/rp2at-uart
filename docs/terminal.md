# Setting up the terminal

RP2AT-UART has no screen and no keyboard of its own. A terminal program on your computer is both: it shows the text
screen of the emulated PC and sends your keys. The connection is the USB-serial adapter (CH340) at a fixed speed of
**921 600 baud**.

Contents:

- [Windows: PuTTY](#windows-putty)
- [Linux: picocom or screen](#linux-picocom-or-screen)
- [The Ctrl+] commands](#the-ctrl-commands)
- [Keyboard notes](#keyboard-notes)
- [Which keys work](#which-keys-work)

## Windows: PuTTY

PuTTY is the recommended terminal. Use version 0.76 or newer.

1. Plug in the USB-serial adapter. In the Windows Device Manager, under "Ports (COM & LPT)", find the port number of
   the CH340 adapter ("USB-SERIAL CH340 (COMx)"; the number differs from computer to computer).
2. Start PuTTY and set:

| PuTTY page | Setting | Value |
|---|---|---|
| Session | Connection type | **Serial** |
| Session | Serial line / Speed | the adapter's COM port / **921600** |
| Connection -> Serial | Data bits, Stop bits, Parity | 8, 1, None |
| Connection -> Serial | Flow control | **None** |
| Window | Columns x Rows | **80 x 25** |
| Window -> Appearance | Font | **Consolas** (Cascadia Mono works too; Courier New spoils the frame characters) |
| Window -> Translation | Remote character set | **UTF-8** |
| Terminal | Local echo, Local line editing | **Force off** |
| Terminal -> Keyboard | The Function keys and keypad | **Xterm 216+** |
| Terminal -> Keyboard | Shift/Ctrl/Alt with the arrow keys | **xterm-style bitmap** |

3. Save the settings under a name (Session -> Saved Sessions -> Save), then click **Open**.

With these settings every key works, including Shift+arrow to select text in EDIT. With PuTTY's default keyboard
settings everything works except Shift+arrow.

![PuTTY "Terminal -> Keyboard" page with Xterm 216+ and xterm-style bitmap](images/putty-settings.png)

You can open PuTTY before or after you power the board. When PuTTY is opened later, press any key: after a minute
without input, the first key redraws the whole screen. **Ctrl+]** then **r** redraws it at any time.

**Not suitable:** Windows Terminal with `plink -serial`. It shows the frame characters wrongly, passes no function
or Alt keys, and uses Ctrl+/- for its zoom. Use PuTTY.

## Linux: picocom or screen

```bash
picocom -b 921600 /dev/ttyUSB0
# or
screen /dev/ttyUSB0 921600
```

- Your user must be in the group `dialout` (`sudo usermod -aG dialout $USER`, then log in again).
- If the service `brltty` grabs the adapter (the port vanishes or cannot be opened), stop it.
- Exit picocom with Ctrl+A, Ctrl+X.
- picocom and screen use **Ctrl+A** as their own command key, so a plain Ctrl+A does not reach DOS. In picocom
  press Ctrl+A twice to send it, or start picocom with `-e x` (then Ctrl+X is the command key: exit with Ctrl+X,
  Ctrl+X). In screen press Ctrl+A, then a.
- The terminal window should have 80 x 25 characters and use UTF-8.
- In xterm, set `metaSendsEscape: true` (then Alt+key works).
- **Xfce terminal:** in *Edit -> Preferences -> Advanced* tick "Disable all menu access keys" (else Alt+letter opens
  the terminal's menu), "Disable menu shortcut key (F10)" and "Disable help window shortcut key (F1)".
- Shortcuts of the desktop itself (for example Alt+F1 in Xfce) never reach the terminal. Change them in the desktop's
  keyboard settings if a DOS program needs them.

Tested with Ubuntu, the Xfce terminal and picocom.

## The Ctrl+] commands

**Ctrl+]** is a reserved key. The next key is a command:

| Keys | Effect |
|---|---|
| Ctrl+], then **r** | Redraw the screen. |
| Ctrl+], then **b** | Restart the emulated PC. Drives C: and B: are saved first ("Saving C: ..." in the last row). |
| Ctrl+], then **s** | Restart the emulated PC straight into the BIOS setup. |
| Ctrl+], then Ctrl+] | Sends a real Ctrl+] to the DOS program. |

On a **German keyboard**, Ctrl+] is **Ctrl and +** (the + key). Ctrl+AltGr+9 does not work: it sends a plain `]`.

## Keyboard notes

- **Do not load KEYB** (for example `KEYB GR`) in DOS. The terminal sends characters, and the firmware types them with
  a US keyboard layout. So every keyboard layout of your computer works as it is.
- **Umlauts** and other characters of the DOS character set (code page 437) work: the firmware types them as Alt+number
  on the keypad. The euro sign does not exist in this character set.
- **Num Lock** is always on in the emulated PC.
- **Pasting** text works up to about 1 KB at a time. Larger pastes into a slow program can lose characters.
- There is **no mouse**.
- The terminal program keeps some keys for itself (often F1, F10, F11 or Ctrl+Shift+...). These never reach the
  board.

## Which keys work

Both the PuTTY and the xterm key codes are understood:

- F1 - F12, the arrow keys, Home, End, PgUp, PgDn, Ins, Del, Backspace, Tab, Shift+Tab, Esc
- Shift, Ctrl and Alt together with the arrow keys, Home/End, Ins/Del, PgUp/PgDn and F1 - F12 (xterm settings, see
  above)
- Alt+letter, Ctrl+letter

The exact byte sequences are listed in [development.md](development.md#keys).
