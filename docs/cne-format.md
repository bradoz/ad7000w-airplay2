# The CnE (settings) section format

The middle section of the `.bcd`, named `cne` here, is the device's "CnE" configuration namespace. In the stock
image it is `0xFAA4` bytes (64164) inside a `0x10000` partition, so there is ~6 KB of headroom to grow it.

## Format: a NUL-delimited text token tree

The entire section is ASCII tokens separated by NUL bytes. There is **no binary index, no length prefixes, no
offset table** — verified: the body contains zero non-text, non-NUL bytes. The parser reads one NUL-terminated
token at a time, so **edits are length-independent** (you can make a value longer or shorter) as long as the CRCs
are recomputed, which `bcdtool.py` does.

Grammar:

| Token | Meaning |
|---|---|
| `[START_OF_ATTR_NAME_SPACE]` / `[END_OF_ATTR_NAME_SPACE]` | whole-token markers (brackets included) that bracket the tree |
| `[Name` (opening bracket, no closing bracket) | opens a group named `Name` |
| `]` (a lone token) | closes the current group |
| anything else | alternating **key**, then **value**, within the current group |

Groups nest. The section ends with `[END_OF_ATTR_NAME_SPACE]` then a NUL, padded with `0xFF` to a multiple of 4
(the stock file has 2 bytes of `0xFF` padding). Keep that convention when an edit changes the length.

## Editing with bcdtool

A same-length value edit, rebuilt and re-validated, changes only the `cne` section and the header CRC — `app` and
`resources` stay byte-for-byte identical:

```
cne CRC  4dc07ca5 -> 4c21d836
app CRC unchanged      : True
resources CRC unchanged: True
```

(`bcdtool.py repack` allows a changed `cne.bin`; it still refuses a changed `app.bin`, whose inner checksums are
not handled.)

## Settings that matter for this project

### Firmware update (`[FirmwareDownload]`, `[FirmwareUpdate]`)

| Key | Default | Note |
|---|---|---|
| `DownloadURL` | `file://USB/0/AD7000W_FW.fw` | the default source is the USB path |
| `FirmwareExt` | `bcd` | expected extension |
| `MCUPresent` | `0` | no separate MCU → USB file is a plain `.bcd`, no `.fw` wrapper |
| `EncryptionMandatory` | `0` | image encryption not required |
| `EmergencyFirmwareUrl` | `none` | — |
| `BCDEncryption_BFKey` / `BFIV` | `FEDCBA9876543210` / `12345678` | BridgeCo placeholder Blowfish key/IV; unused while encryption is off |

### The shell (`[UartSwitch]`, `[CommunicationSettings]`)

| Key | Default | Note |
|---|---|---|
| `UartSwitch/TelnetShellEnable` | **`1`** | already "enabled" in the factory defaults |
| `UartSwitch/TelnetShellPort` | `8000` | — |
| `CommunicationSettings/Shell` | `UART1` | the interactive shell is routed to the **serial** port, not telnet |
| `CommunicationSettings/TelnetPort` | `10000` | — |

## Why enabling telnet is NOT just a byte flip

The factory defaults already set `TelnetShellEnable = 1`, yet on the running speaker **nothing listens on 8000,
10000, or 23** (only 80, 443, 1900, 8080 and the AirPlay port are open). Two reasons this setting alone is not enough:

1. **The live config is a separate writable store.** The `cne` in this image is the factory *template*. The
   running unit keeps its working settings in its own CnE partition, seeded once at manufacture. Changing the
   template changes what a settings-wiping reflash would re-seed, not necessarily the current live value.
2. **The service is gated in the application.** The app carries `TelnetShellServiceImpl` / `TELNET_SHELL_MODULE`,
   and `Shell = UART1` routes the interactive shell to the serial UART. Whether the telnet shell service is ever
   instantiated is decided by app code, not by this one flag. This needs confirming in the `app` section before any
   telnet-enabling image is worth building.

**Consequence:** the dependable way to a shell is still the **serial UART1** (which `Shell = UART1` confirms is
live) — i.e. opening the case and attaching a 3.3 V serial adapter. A settings-only telnet image is worth trying,
but it is a hypothesis, not a known-good switch.
