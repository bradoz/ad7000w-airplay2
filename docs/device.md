# The running device

What the stock speaker does on the network, and what it runs. Observed on one unit on firmware
`s9110.102.3710` (2012-04-15) — the last release, and the same version as the preserved image.
Device-specific identifiers (MAC, IP, Wi-Fi names) are deliberately kept out of this repo.

## Operating system: KnOS, *not* Linux

The stock firmware runs **KnOS 3.2** (`KnOS/3.2 bridgeCo-DMP/3.0`), BridgeCo's proprietary real-time OS —
confirmed by strings throughout the `app` section (`KnOSStreamDevice`, `KnOSSysDev_TelnetShell`, `DMP 3.x`,
`APP:JB21.0-Ref/HW:JukeBlox2`). There is **no Linux kernel on the stock box.** This project replaces KnOS
as a whole ([modern-kernel.md](modern-kernel.md)).

The build string in the image: `...JB3_0F_edmp_16MB_NOR-3.8.0-9110_ER--20120413...` — JukeBlox 2.x "edmp"
reference application, product 3.8.0, build 9110, for a 16 MB-NOR board class (the actual part is 8 MiB; see
[hardware.md](hardware.md)).

## Network services (open TCP ports)

| Port | Service | Notes |
|---|---|---|
| 80 | GoAhead web server | config + firmware update UI; **no authentication** |
| 443 | TLS | handshake too old for a modern client (SEC_E_ALGORITHM_MISMATCH) |
| 1024-1026 | AirPlay 1 / AirTunes | RTSP, `Server: AirTunes/103.2`. **The port changes between boots** (1024, 1025 and 1026 seen): read it from the `_raop._tcp` mDNS record |
| 1900 | SSDP (UPnP discovery) | did not answer an M-SEARCH in testing |
| 8080 | UPnP/DLNA MediaRenderer | AVTransport, RenderingControl, ConnectionManager |

### DLNA renderer (port 8080)

Services: `urn:schemas-upnp-org:device:MediaRenderer:1`, DLNADOC `DMR-1.50`, hardware id
`BridgecoCE2DM870_0xBD`. Supported sink formats (`GetProtocolInfo`): LPCM (L16 44.1/48 kHz mono/stereo),
MP3, WMA (base/full), AAC ADTS. No FLAC.

AVTransport actions: SetAVTransportURI, Play/Pause/Stop/Seek/Next/Previous/SetPlayMode, Get* queries.
RenderingControl: Get/SetVolume, Get/SetMute, ListPresets/SelectPreset.

**Stability quirk:** after a handful of SOAP control queries in quick succession, the port-8080 service stopped
replying (TCP still accepted, no response) while port 80 and AirPlay kept working. A power cycle cleared it. Treat
the DLNA stack as fragile; prefer AirPlay for anything that must be reliable.

**AirPlay discovery is mDNS**, so senders on another subnet do not see the speaker unless the router reflects mDNS.
Its TCP services can still be reached across subnets if the router allows it.

## Internet features that depend on dead servers

The firmware's internet radio / update features point at BridgeCo infrastructure that no longer exists:

- `http://bridgeco.vtuner.com/setupapp/bridgeco/asp/BrowseXML/loginXML.asp` (and `bridgeco2.vtuner.com`) — vTuner
  internet-radio backend
- `http://www.bridgeco-jukeblox.net/download/index.xml` — the firmware update index (`FirmwareIndexPage`)
- Shoutcast stream processing with DTCP-IP hooks

All are reachable only as URLs in the `cne` settings, so they could be pointed at other servers without
touching code.
