# Installing, step by step

This replaces the whole firmware of a Philips Fidelio AD7000W speaker with a current Linux system that receives AirPlay 2. It takes about ten minutes. You
need no soldering, no cable and no experience with Linux, only a computer and a command window.

> **This can break the speaker for good.** It was tested on **one** speaker. If both the new system and Philips' updater fail, there is no
> way back without opening the case. If you cannot accept that, stop here.

**You gain:** AirPlay 2 from a current iPhone, iPad or Mac, Apple Home with controls and artwork, an optional PIN, and a current
Linux kernel with new drivers instead of software from 2012.
**You lose:** Philips' web page and app, and the use of the USB port. You can go back to Philips' firmware.

## Before you start

1. **Check the model.** The label must say **AD7000W** (the /12 or /37 behind it is the country version; only one speaker was tested, so
   nobody knows yet whether all of them work). Other Fidelio models are different inside. The installer stops if the speaker gives
   another name.
2. **Check your Wi-Fi.** It must be **2.4 GHz with WPA2**. If your router says "WPA2/WPA3", make a guest or IoT network with WPA2 only for the
   installation: Philips' firmware often fails to join the mixed kind. Afterwards you can move the speaker to another network.
3. **Get the speaker onto that Wi-Fi**, still with Philips' firmware. If it plays AirPlay already, it is. If not:
   - Hold the button at the back for about 10 seconds, until its light flashes orange.
   - On a computer, join the Wi-Fi network called "Philips AD7000W ...". It is open and 2.4 GHz only.
   - Open <http://192.168.1.1>, choose your network, type its password, and click Apply. The page may show no answer; that is normal.
   - The speaker beeps and the light turns solid green. Join your own network with the computer again.
4. **Get Python** 3.8 or later on a computer in the same network.
   - Windows: install Python from the Microsoft Store or <https://www.python.org/downloads/>.
   - Mac: the installer from <https://www.python.org/downloads/>.
   - Linux: it is already there.
5. **Download this project:** on its GitHub page click **Code**, then **Download ZIP**, and unpack it.

## Install

1. Open a command window in the unpacked folder (the one with `install.py`).
   - Windows: open the folder, right-click an empty spot, **Open in Terminal**.
   - Mac: open Terminal, type `cd ` with a space, drag the folder into the window, press Enter.
2. Type this and press Enter. On a Mac or Linux write `python3` instead of `python`.

   ```
   python install.py
   ```

3. The installer names the speaker it found and the Wi-Fi network it will use. Then it asks for a password of at least 8 characters for the
   speaker's own menu. Think up a new one and write it down; nothing shows while you type it.
4. If everything is right, type `yes`.
5. Wait about four minutes. **Do not unplug the speaker** while it says "Writing".
6. When it says "Done", play something to **Fidelio** from your iPhone, iPad or Mac. Turn the volume down first.

Until you type `yes`, nothing on the speaker has changed. Philips' updater checks the image before anything is written.

**Keep the folder `my-speaker`.** It holds the speaker's keys and Wi-Fi network for the next time. It contains your Wi-Fi password: do not
share it.

## The speaker's menu

In the command window type `ssh root@` and the address the installer showed, for example `ssh root@192.168.1.50`. Answer `yes` to the
question about the key the first time, and type the password you chose. The menu sets the name, Wi-Fi networks, a PIN and the volume.

**Apple Home:** choose `h` in the menu and answer `y`. Then, within five minutes, in the Home app: **+**, **Add Accessory**, **More options**,
and choose the speaker. A PIN and Apple Home do not work together; in Apple Home, the home's settings decide who may play.

## What the light in the back button means

| Light | Meaning |
|---|---|
| Solid green | Playing, or just used |
| Flashing red | Saving power after a long time without music. Normal; it wakes up when you play |

## Updating later, or going back

Both start the same way: log in to the menu, choose `9` (Philips' updater), wait a minute. Then

- for a **newer version**, download the project again, copy your `my-speaker` folder into it, and run `python install.py`;
- for **Philips' firmware**, run `python install.py --original`.

Both erase the settings made in the menu, and Apple Home needs the speaker removed and added again.

## If something goes wrong

| What you see | What to do |
|---|---|
| The installer stops before "Writing" | Nothing was written. Read its message and start it again |
| "CERTIFICATE_VERIFY_FAILED" on a Mac | Open the Python folder in Applications, double-click **Install Certificates.command**, and start again |
| "No speaker found" | Is the computer in the same network, without a VPN? Your router lists the speaker's address: `python install.py --ip ADDRESS` |
| The speaker does not come back after "Writing" | Wait five minutes. After a failure it starts Philips' updater by itself. Run `python install.py` again |
| Still nothing | Unplug it for 10 seconds, plug it in, wait five minutes, and try again |
| Philips' firmware lost the Wi-Fi | Hold the button for 10 seconds, as in "Before you start", 3 |
| It played, but cannot be seen in AirPlay | The phone must be in a network that reaches the speaker's; guest networks often do not. Add your main network in the menu |

Technical details: [update-recovery.md](update-recovery.md).
