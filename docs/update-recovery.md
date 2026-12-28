# Updating and recovery

How an image gets onto the speaker, and what can be recovered **without opening the case**. Tested on one speaker.

| Way | When | How |
|---|---|---|
| Philips' updater | first installation, going back, emergencies | `install.py` ([install.md](install.md)) |
| Linux itself | your own builds | `python linux/make.py NUMBER --install`, about 45 s |

Neither writes the two start programs (BL1, and BL2, which contains the updater). They are the safety net: **never write them.**

## What a failure leads to

| What happens | Result | Tested |
|---|---|---|
| The image is damaged | the start code finds the wrong checksum and starts the updater | once |
| The image starts and hangs | the watchdog resets the chip into the updater | yes; after a power cycle it took up to four minutes |
| Power cut while Linux installs an image | the header is written last, so it should lead to the updater | **no** |
| The updater has no Wi-Fi settings | **it cannot be reached on any network** | once; a 10 s power cycle brought the application back |
| BL1 or BL2 is damaged | only a serial cable or a flash programmer helps, in the opened case ([hardware.md](hardware.md)) | no |

So **an image must have working Wi-Fi settings built in.** The updater takes them from the image's `cne` section, `Networking/DrvCfg/WlanCfg/Profile1`:
`SSID`, `Security` = `WPAPSK`, `WPAPSK/Passphrase`, `WPAPSK/Cipher` = `AES`. Such an image holds the password in plain text: never publish it.

**After a change to the kernel or the start, check that the updater still accepts an upload when started from the new image.** What ran before
can disturb it: one experimental image made its web server stop answering after every upload.

## Philips' updater

From Philips' firmware:

1. `GET /goform/formPrepareFirmwareUpdateHandler?button=++++++Ok++++++`. The reply can take over 8 s.
2. `GET /1000/firmware_update_prepare_indication.asp`. Without loading this page the speaker stays in the normal firmware.
3. After about 30 s, `/` redirects to `/bl_index.asp`: the updater is running. The light flashes orange or red.

From our system: menu, `9`. Then, for both:

4. `GET /1000/bl_firmware_update.asp`. **It arms the upload**; without it the result of the check is lost.
5. `POST /goform/formPostHandler`, multipart, file field `appFirmware`. Go on only if it redirects to `bl_confirm_download.asp`, which shows the
   new and the current version. Nothing is written before the next step.
6. `GET /goform/formDownloadConfirmationHandler?button=++++++Ok++++++` starts the writing.
7. Poll `/1000/firmware_update/bl_flash_burn_status.asp` until "100% completed successfully", about 75 s. It stops answering for up to 30 s
   along the way. The speaker restarts by itself.

A freshly started updater shows the previous file's name at "0% completed" and version `-1.-1`. That is its idle state. If it does not answer,
wait some minutes before unplugging.

Writing this way replaces the Wi-Fi settings with those of the image, and erases the settings made in our menu.

## From Linux

`linux/tools/appimage.py` makes the exact contents of the application area, as Philips' updater would write them. On the speaker, `update FILE MD5`
compares the checksum and calls `norapp`, which locks itself into memory, stops all other programs, writes only the blocks that differ,
compares them and restarts the chip. The header is erased first and written last.

To restart into the application and not the updater, the words at 0xB1005000 and 0xB1005008 must be 0 when the watchdog runs out.

## Wi-Fi setup of Philips' firmware

1. Hold the button at the back for about 10 s until the light flashes orange.
2. Join the open network `Philips AD7000W...` (2.4 GHz).
3. Use the page at `http://192.168.1.1`, or `GET /goform/formHandlerConfigureProfileSettings` with `SSID=MANUAL`, `SSID1=<name>`,
   `Security1=WPAPSK` (also for WPA2), `Passphrase1=<key>`, `Cipher1=AES`, `DHCPClient=` and the form's other fields empty. **Leave out** `IP`,
   `Mask`, `DefGW` and `DNSSrv1/2`: the page disables them when DHCP is on.
4. The connection drops without a reply. That is normal and does not prove that the speaker joined. A beep and a solid green light do.

- **Do not send these settings while the speaker is on Wi-Fi already.** It lost its Wi-Fi each time (2 of 2), also with the right password.
  The page `/1000/wireless_network_config.asp` shows the network and password in use; `install.py` reads them there.
- A network with WPA2 only worked every time (3 of 3). A mixed WPA2/WPA3 network worked once and failed twice.

## USB

Philips' firmware has a hidden handler (`formPrepareFirmwareUpdateHandlerviaUSB`) that reads `AD7000W_FW.fw`, a renamed `.bcd`, from a USB stick.
Not tested, and it needs the application to be running.
