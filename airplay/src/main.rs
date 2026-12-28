//! AirPlay 1/2 receiver for the Philips AD7000W, on shairplay-rust. Structure, output timing and AAC decoder come from
//! zd1 (https://github.com/pawlowskialex/zd1, MIT, Copyright (c) 2026 Alex Pawlowski). The ARM decodes everything.

use shairplay::decoder::{Codec, builtin};
use shairplay::{
    AudioFormat, AudioHandler, AudioSession, DeviceIdentity, HomeAccess, HomeConfiguration, HomeSetup, PairingStore, RaopServer, RemoteCommand, RemoteControl,
    SampleFormat, Samples,
};
use std::sync::{Arc, Mutex};
use tokio::signal::unix::{SignalKind, signal};

mod device;
mod guard;
mod output;
mod queue;
mod speaker;

use output::{Output, Stream};
use speaker::Speaker;

type Remote = Arc<Mutex<Option<Arc<dyn RemoteControl>>>>;

struct Handler {
    out: Output,
    speaker: Speaker,
    connections: Mutex<usize>,
    remote: Remote, // the phone, to move its volume slider
}

fn percent_from_db(db: f32) -> u32 {
    if db <= -30.0 { 0 } else { (((db + 30.0) * 100.0 / 30.0 + 0.5) as u32).min(100) }
}

fn db_from_percent(p: u32) -> f32 {
    if p == 0 { -144.0 } else { p.min(100) as f32 * 0.3 - 30.0 }
}

impl AudioHandler for Handler {
    fn audio_init(&self, format: AudioFormat) -> Box<dyn AudioSession> {
        let bits = if format.format == SampleFormat::S32 { 32 } else { 16 };
        tracing::info!(rate = format.sample_rate, channels = format.channels, bits, "stream");
        let stream = self.out.start_stream(format.sample_rate, format.channels, bits);
        Box::new(Session { out: self.out.clone(), stream })
    }

    fn on_volume(&self, db: f32) {
        let percent = percent_from_db(db);
        tracing::info!(db, percent, "volume");
        self.speaker.volume(percent);
    }

    // what a sender starts from
    fn volume(&self) -> Option<f32> {
        Some(db_from_percent(self.speaker.percent()))
    }

    fn on_remote_control(&self, remote: Arc<dyn RemoteControl>) {
        *self.remote.lock().unwrap() = Some(remote);
    }

    fn on_client_connected(&self, _addr: &str) {
        *self.connections.lock().unwrap() += 1;
        tracing::info!("sender connected");
    }

    fn on_client_disconnected(&self, _addr: &str) {
        let mut n = self.connections.lock().unwrap();
        *n = n.saturating_sub(1);
        tracing::info!(left = *n, "sender connection closed");
        if *n == 0 {
            self.remote.lock().unwrap().take();
            self.out.stop();
        }
    }
}

struct Session {
    out: Output,
    stream: Stream,
}

impl AudioSession for Session {
    fn audio(&mut self, samples: Samples<'_>, play_at_ns: Option<u64>) {
        match samples {
            Samples::S16(s) => self.out.push(self.stream, s, play_at_ns),
            Samples::S32(s) => self.out.push(self.stream, s, play_at_ns),
            Samples::F32(_) => {} // never: integer samples were asked for
        }
    }

    fn audio_flush(&mut self) {
        self.out.flush(self.stream);
    }
}

/// The identity comes with the image, so phones see the same speaker after every start. The devices that paired with the
/// PIN are in `file`, a line for each: identifier in hex, key in hex, 1 for one that may add others. A script saves it.
struct Store {
    seed: Option<[u8; 32]>,
    file: Option<String>,
    peers: Mutex<Vec<(String, [u8; 32], bool)>>,
}

type Peer = (String, [u8; 32], bool);

fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}

fn peer_line(p: &Peer) -> String {
    format!("{} {} {}\n", hex(p.0.as_bytes()), hex(&p.1), p.2 as u8)
}

fn peer(line: &str) -> Option<Peer> {
    let mut parts = line.split(' ');
    let (id, key, admin) = (parts.next()?, seed(parts.next()?)?, parts.next()? == "1");
    if !id.is_ascii() || id.is_empty() || id.len() % 2 != 0 {
        return None;
    }
    let id: Option<Vec<u8>> = (0..id.len()).step_by(2).map(|i| u8::from_str_radix(&id[i..i + 2], 16).ok()).collect();
    Some((String::from_utf8(id?).ok()?, key, admin))
}

impl Store {
    fn save(&self, peers: &[Peer]) {
        let text: String = peers.iter().map(peer_line).collect();
        if let Some(Err(e)) = self.file.as_ref().map(|f| std::fs::write(f, text)) {
            tracing::warn!(%e, "the paired devices are not saved");
        }
    }
}

fn seed(text: &str) -> Option<[u8; 32]> {
    let text = text.trim();
    let mut out = [0; 32];
    if text.len() != 64 || !text.is_ascii() {
        return None;
    }
    for (i, b) in out.iter_mut().enumerate() {
        *b = u8::from_str_radix(&text[2 * i..2 * i + 2], 16).ok()?;
    }
    Some(out)
}

impl PairingStore for Store {
    fn get(&self, id: &str) -> Option<[u8; 32]> {
        self.peers.lock().unwrap().iter().find(|p| p.0 == id).map(|p| p.1)
    }
    fn put(&self, id: &str, key: [u8; 32], admin: bool) -> bool {
        let mut p = self.peers.lock().unwrap();
        p.retain(|p| p.0 != id);
        if p.len() >= 16 {
            let i = p.iter().position(|p| !p.2).unwrap_or(0); // a home's admin last
            p.remove(i);
        }
        p.push((id.to_string(), key, admin));
        self.save(&p);
        true
    }
    fn remove(&self, id: &str) {
        let mut p = self.peers.lock().unwrap();
        p.retain(|p| p.0 != id);
        self.save(&p);
    }
    fn list(&self) -> Vec<(String, [u8; 32], bool)> {
        self.peers.lock().unwrap().clone()
    }
    fn load_identity(&self) -> Option<[u8; 32]> {
        self.seed
    }
}

/// Adding the speaker to a home in Apple's Home app. Anybody in the network could ask first, so the owner opens a window of
/// some minutes through the menu: ALLOW then holds the uptime in seconds at which it closes. What the Home app decided is
/// in `file`, "1 0": set up for access control, members only. A script saves it.
struct Home {
    file: Option<String>,
}

const ALLOW: &str = "/tmp/home.allow";

fn home_line(c: &HomeConfiguration) -> String {
    format!("{} {}\n", c.access_control as u8, (c.access == HomeAccess::HomeMembers) as u8)
}

fn home(text: &str) -> HomeConfiguration {
    let mut c = HomeConfiguration::default();
    if let [a @ (b'0' | b'1'), b' ', m @ (b'0' | b'1')] = text.trim().as_bytes() {
        c.access_control = *a == b'1';
        c.access = if *m == b'1' { HomeAccess::HomeMembers } else { HomeAccess::Everyone };
    }
    c
}

impl HomeSetup for Home {
    fn allow_setup(&self, peer: std::net::IpAddr) -> bool {
        let until = std::fs::read_to_string(ALLOW).ok().and_then(|t| t.trim().parse::<u64>().ok()).unwrap_or(0);
        let yes = device::mono_ns() / 1_000_000_000 < until;
        tracing::info!(%peer, yes, "the Home app asks to add the speaker");
        yes
    }
    fn configuration(&self) -> HomeConfiguration {
        self.file.as_ref().and_then(|f| std::fs::read_to_string(f).ok()).map(|t| home(&t)).unwrap_or_default()
    }
    fn configured(&self, c: &HomeConfiguration) {
        if let Some(Err(e)) = self.file.as_ref().map(|f| std::fs::write(f, home_line(c))) {
            tracing::warn!(%e, "the home is not saved");
        }
    }
}

fn mac() -> Option<[u8; 6]> {
    let text = ["wlan0", "eth0"].iter().find_map(|i| std::fs::read_to_string(format!("/sys/class/net/{i}/address")).ok())?;
    let mut out = [0; 6];
    let mut parts = text.trim().split(':');
    for b in &mut out {
        *b = u8::from_str_radix(parts.next()?, 16).ok()?;
    }
    Some(out)
}

const USAGE: &str = "airplay [--name NAME] [--identity FILE] [--buffer-kb KB] [--volume PERCENT] [--loudest 0..240] [--pin FILE] [--pairings FILE] [--home FILE] [--state FILE] [--ptp-log FILE] [-v]";

fn usage() -> ! {
    eprintln!("usage: {USAGE}");
    std::process::exit(2)
}

/// The kernel collects no randomness on this speaker (entropy_avail stays 0), so programs that wait for some would wait
/// forever. Give the pool the image's secret identity, the time of start and the jitter of short sleeps.
fn seed_random(identity: &str) {
    const RNDADDENTROPY: u32 = 0x4008_5203;
    #[repr(C)]
    struct Pool {
        bits: i32,
        size: i32,
        data: [u64; 64],
    }
    let mut p = Pool { bits: 512, size: 512, data: [0; 64] };
    for (i, w) in p.data.iter_mut().enumerate() {
        std::thread::sleep(std::time::Duration::from_micros(50));
        *w = device::mono_ns() ^ (i as u64) << 56;
    }
    let secret = std::fs::read(identity).unwrap_or_default();
    for (i, b) in secret.iter().enumerate() {
        p.data[i % 64] ^= (*b as u64) << (8 * (i / 64 % 8)) << 16;
    }
    let ok = std::fs::File::open("/dev/urandom")
        .is_ok_and(|f| unsafe { libc::ioctl(std::os::fd::AsRawFd::as_raw_fd(&f), RNDADDENTROPY as _, &p) } == 0);
    if !ok {
        eprintln!("airplay: can't seed the kernel's random numbers");
    }
}

fn main() {
    // before all other programs, for every thread started from here on: under load the decoder ran short
    unsafe { libc::setpriority(libc::PRIO_PROCESS, 0, -15) };
    zd1_compat::init();
    if unsafe { libc::geteuid() } == 0 {
        seed_random("/etc/airplay.identity"); // the old system; the modern one collects its own, and runs this as a plain user
    }
    guard::close();
    run();
}

#[tokio::main(flavor = "current_thread")]
async fn run() {
    let (mut name, mut identity) = ("Fidelio".to_string(), "/etc/airplay.identity".to_string());
    let (mut buffer_kb, mut volume, mut loudest, mut verbose) = (768u32, 25u32, 0u32, false);
    let (mut ptp_log, mut pin, mut pairings, mut state, mut home_file) = (None, None, None, None, None);
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        if a == "-v" {
            verbose = true;
            continue;
        }
        let v = args.next().unwrap_or_else(|| usage());
        let number = || v.parse().unwrap_or_else(|_| usage());
        match a.as_str() {
            "--name" => name = v,
            "--identity" => identity = v,
            "--buffer-kb" => buffer_kb = number(),
            "--volume" => volume = number(),
            "--loudest" => loudest = number(),
            "--ptp-log" => ptp_log = Some(v),
            "--pin" => pin = Some(v), // a file, because everybody can see the arguments
            "--pairings" => pairings = Some(v),
            "--state" => state = Some(v),
            "--home" => home_file = Some(v),
            _ => usage(),
        }
    }
    tracing_subscriber::fmt()
        .with_max_level(if verbose { tracing::Level::DEBUG } else { tracing::Level::INFO })
        .with_ansi(false)
        .with_writer(std::io::stderr)
        .log_internal_errors(false)
        .init();

    let mac = mac().unwrap_or([2, 0, 0, 0, 0, 1]);
    let speaker = Speaker::new(volume.min(100), loudest, state);
    let remote = Remote::default();
    let phone = remote.clone();
    speaker.listen(move |percent| {
        let phone = phone.lock().unwrap().clone();
        if let Some(Err(e)) = phone.map(|p| p.send_command(RemoteCommand::SetVolume(percent as u8))) {
            tracing::warn!(%e, "the phone's slider");
        }
    });
    let out = Output::start(speaker.clone());
    let store = Store {
        seed: std::fs::read_to_string(&identity).ok().and_then(|t| seed(&t)),
        peers: Mutex::new(
            pairings.as_ref().and_then(|f| std::fs::read_to_string(f).ok()).iter().flat_map(|t| t.lines()).filter_map(peer).collect(),
        ),
        file: pairings,
    };
    if store.seed.is_none() {
        tracing::warn!("no identity: a new one until the next start");
    }
    let mut builder = RaopServer::builder();
    if let Some(file) = pin {
        // asked for one but none there: rather not start than play for everybody
        let text = std::fs::read_to_string(&file).unwrap_or_default();
        let text = text.trim();
        if text.len() < 4 || !text.bytes().all(|b| b.is_ascii_digit()) {
            eprintln!("airplay: no PIN in {file}");
            std::process::exit(1);
        }
        builder = builder.pin(text);
    } else if home_file.is_some() {
        builder = builder.home(Arc::new(Home { file: home_file }));
    }
    if let Some(file) = ptp_log {
        builder = builder.ptp_log(file); // every clock sample, for studying the timing
    }
    let server = builder
        .name(name.clone())
        .max_artwork_size(2 * 1024 * 1024) // the memory is small; a larger one ends the connection
        .identity(DeviceIdentity {
            model: "AD7000W".into(),
            manufacturer: Some("Philips".into()),
            serial_number: None,
            firmware_version: env!("CARGO_PKG_VERSION").into(),
            os_version: None,
        })
        .hwaddr(mac.to_vec())
        .sample_format(SampleFormat::Integer)
        .audio_buffer_size(buffer_kb * 1024)
        .decoders(Arc::new(|info| match info.codec {
            Codec::Aac => zd1_aac::decoder(info.sample_rate, info.channels),
            _ => builtin(info),
        }))
        .pairing_store(Arc::new(store))
        .max_clients(4)
        .build(Arc::new(Handler { out, speaker, connections: Mutex::new(0), remote }));
    let mut server = match server {
        Ok(s) => s,
        Err(e) => {
            eprintln!("airplay: {e}");
            std::process::exit(1);
        }
    };
    if let Err(e) = server.start().await {
        eprintln!("airplay: {e}");
        std::process::exit(1);
    }
    tracing::info!(name, "receiver up");
    let mut term = signal(SignalKind::terminate()).expect("a SIGTERM handler");
    tokio::select! {
        _ = term.recv() => {}
        _ = tokio::signal::ctrl_c() => {}
    }
    tracing::info!("stopping");
    server.stop().await;
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn volume_there_and_back() {
        for p in 0..=100 {
            assert_eq!(percent_from_db(db_from_percent(p)), p);
        }
    }

    #[test]
    fn paired_devices_there_and_back() {
        let p = ("a b-\u{e4}".to_string(), [0xa5; 32], true);
        assert_eq!(peer(peer_line(&p).trim_end()), Some(p));
        assert_eq!(peer("zz 00 1"), None);
        assert_eq!(peer(""), None);
    }

    #[test]
    fn home_there_and_back() {
        let c = HomeConfiguration { access_control: true, access: HomeAccess::HomeMembers, name: None };
        assert_eq!(home(&home_line(&c)), c);
        assert_eq!(home("2 1"), HomeConfiguration::default());
        assert_eq!(home(""), HomeConfiguration::default());
    }

    #[test]
    fn identity_text() {
        assert_eq!(seed(&"0a".repeat(32)), Some([10; 32]));
        assert_eq!(seed("0a"), None);
    }
}
