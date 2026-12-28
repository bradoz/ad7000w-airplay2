# Firmware format

From the stock image `s9110.102.3710_bcd.bcd` (built 2012-04-15). Integers are little-endian.

## Header (0xB8 bytes)

| Offset | Meaning |
|---|---|
| 0x00 | Magic `bCoD` |
| 0x08 | Build date, ASCII `YYYYMMDDhhmmss` |
| 0x1C | Build number (9110) |
| 0x20 | Hardware ID (0xBD) |
| 0x2C | CRC32 of bytes 0x00-0xAF, with this field set to zero |
| 0x30, 0x50, 0x70 | Section entries |
| 0xB0 | ASCII `DMP 3.x` |

Each section entry holds five 32-bit values: file offset, flash address, length, CRC32 of the contents, and partition
size (inferred from the layout). All CRCs are standard CRC32, as in zlib. Sections are contiguous and the file is padded
with 0xFF to a multiple of 0x400.

| Section | Flash address | Length | Partition | Contents |
|---|---|---|---|---|
| app | 0x401C0000 | 0x48DE0C | 0x560000 | Preloader and ARM/Thumb application |
| cne | 0 (as stored) | 0xFAA4 | 0x10000 | Default settings |
| resources | 0x40720000 | 0x385A0 | 0xE0000 | Web pages and other resources |

The app section starts with Philips' start code (8 KB). It compares checksums of the application behind it before starting it;
`linux/preloader.py` renews them.

There is no signature: the updater accepts images with changed contents and right checksums.

## The image tool

`bcdtool.py` verifies, unpacks, changes and rebuilds such files. It needs only Python, works on files and never contacts a speaker.
The stock image: see [firmware/](../firmware/README.md).

```
python bcdtool.py info firmware/s9110.102.3710_bcd.bcd
python bcdtool.py unpack firmware/s9110.102.3710_bcd.bcd firmware/unpacked
python bcdtool.py repack firmware/unpacked firmware/rebuilt.bcd
python bcdtool.py replace-text firmware/s9110.102.3710_bcd.bcd firmware/test.bcd "old text" "new text"
```

It does not overwrite files. `repack` refuses a changed `app.bin`, because it does not renew the inner checksums.
