//! The main board, through the link program's pipe (linux/tools/link.c, docs/main-board.md): volume and play state, in the
//! words of the stock firmware. Samples always go out at full scale; the main board sets the volume.

use std::io::{BufRead, Write};
use std::os::unix::fs::OpenOptionsExt;
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

const PIPE: &str = "/tmp/link";
const EVENTS: &str = "/tmp/link.events";
const QUIETEST: u32 = 240;
const MUTE: u32 = 241;

#[derive(Clone)]
pub struct Speaker(Arc<Mutex<State>>);

struct State {
    playing: bool,
    percent: u32,
    loudest: u32,
    sent: Option<u32>,
    pressed: Option<Instant>, // the last volume change at the speaker
    file: Option<String>,     // where scripts read the play state and the volume
}

impl State {
    /// The board's attenuation: 240 quietest, 0 loudest; a phone's 100 % is `loudest`.
    fn attenuation(&self) -> u32 {
        if self.percent == 0 { MUTE } else { QUIETEST - ((QUIETEST - self.loudest) * self.percent.min(100) + 50) / 100 }
    }

    /// The phone's percentage for the board's attenuation.
    fn percent_at(&self, attenuation: u32) -> u32 {
        let range = (QUIETEST - self.loudest).max(1);
        if attenuation >= MUTE { 0 } else { (((QUIETEST - attenuation) * 100 + range / 2) / range).min(100) }
    }

    /// "playing 25" or "stopped 25", for the scripts that keep the volume over a restart.
    fn tell(&self) {
        if let Some(f) = &self.file {
            let _ = std::fs::write(f, format!("{} {}\n", if self.playing { "playing" } else { "stopped" }, self.percent));
        }
    }

    fn send_volume(&mut self, again: bool) {
        let a = self.attenuation();
        if again || self.sent != Some(a) {
            self.sent = Some(a);
            line(&format!("x 64 03 03 01 {a:02x}\n"));
        }
    }
}

/// The attenuation in `64 03 03 01 VV`, a volume change at the speaker.
fn volume_event(text: &str) -> Option<u32> {
    u32::from_str_radix(text.trim().strip_prefix("64 03 03 01 ")?, 16).ok()
}

/// The status picture; `~` stands for a new line.
fn view(play: &str, busy: u32) -> String {
    format!(
        "m 71 <view id=\"status\">~  <icon id=\"play\">{play}</icon>~  <icon id=\"shuffle\">empty</icon>~  \
         <icon id=\"repeat\">empty</icon>~  <value id=\"busy\" min=\"0\" max=\"1\">{busy}</value>~</view>\n"
    )
}

fn line(text: &str) {
    let pipe = std::fs::OpenOptions::new().write(true).custom_flags(libc::O_NONBLOCK).open(PIPE);
    if let Err(e) = pipe.and_then(|mut p| p.write_all(text.as_bytes())) {
        tracing::warn!(%e, "no link to the main board");
    }
}

impl Speaker {
    pub fn new(percent: u32, loudest: u32, file: Option<String>) -> Self {
        let s = Speaker(Arc::new(Mutex::new(State { playing: false, percent, loudest: loudest.min(QUIETEST), sent: None, pressed: None, file })));
        s.0.lock().unwrap().tell();
        s.0.lock().unwrap().send_volume(true);
        s
    }

    pub fn volume(&self, percent: u32) {
        let mut s = self.0.lock().unwrap();
        // the phone answers a change made at the speaker with its own slider's nearest step: that must not undo it
        if s.pressed.is_some_and(|t| t.elapsed() < Duration::from_secs(1)) && s.percent.abs_diff(percent) <= 8 {
            return;
        }
        s.percent = percent;
        s.tell();
        s.send_volume(false);
    }

    /// Follow the speaker's own volume buttons: `changed` gets the new percentage.
    pub fn listen(&self, changed: impl Fn(u32) + Send + 'static) {
        let me = self.clone();
        std::thread::Builder::new()
            .name("buttons".into())
            .stack_size(64 * 1024)
            .spawn(move || {
                // read and write: the pipe never ends
                let Ok(pipe) = std::fs::OpenOptions::new().read(true).write(true).open(EVENTS) else {
                    tracing::warn!("no events from the main board");
                    return;
                };
                for text in std::io::BufReader::with_capacity(256, pipe).lines().map_while(Result::ok) {
                    let Some(a) = volume_event(&text) else {
                        tracing::info!(text, "main board");
                        continue;
                    };
                    let percent = {
                        let mut s = me.0.lock().unwrap();
                        s.percent = s.percent_at(a);
                        s.pressed = Some(Instant::now());
                        s.tell();
                        // the board's own value back to it, but never past the limit
                        let a = if a > QUIETEST { MUTE } else { a.max(s.loudest) };
                        s.sent = Some(a);
                        line(&format!("x 64 03 03 01 {a:02x}\n"));
                        s.percent
                    };
                    tracing::info!(attenuation = a, percent, "volume at the speaker");
                    changed(percent);
                }
            })
            .expect("a thread for the buttons");
    }

    pub fn percent(&self) -> u32 {
        self.0.lock().unwrap().percent
    }

    pub fn state(&self, state: &'static str) {
        let mut s = self.0.lock().unwrap();
        let playing = state == "playing";
        if s.playing == playing {
            return;
        }
        s.playing = playing;
        s.tell();
        tracing::info!(state, "speaker");
        if playing {
            line("x 64 03 01 01 00\n");
            line("f 227 02 00\n");
            line(&view("empty", 1));
            line(&view("play", 0));
        } else {
            line("f 227 03 00\n");
            line(&view("empty", 0));
        }
        if playing {
            s.send_volume(true);
            s.pressed = None;
            // the board drops a volume that comes while it switches to AirPlay, and uses its own from last time
            let me = self.clone();
            let _ = std::thread::Builder::new().name("volume".into()).stack_size(64 * 1024).spawn(move || {
                for wait in [700, 1500] {
                    std::thread::sleep(Duration::from_millis(wait));
                    let mut s = me.0.lock().unwrap();
                    if !s.playing || s.pressed.is_some() {
                        return;
                    }
                    s.send_volume(true);
                }
            });
        }
    }

    /// Another source has the speaker: there is none here.
    pub fn yielded(&self) -> bool {
        false
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn volume_scale() {
        let at = |percent, loudest| State { playing: false, percent, loudest, sent: None, pressed: None, file: None }.attenuation();
        assert_eq!(at(0, 100), MUTE);
        assert_eq!(at(1, 100), 239);
        assert_eq!(at(100, 100), 100);
        assert_eq!(at(25, 0), 180); // what the stock firmware sends for 25 %
        for p in 1..100 {
            assert!(at(p, 100) >= at(p + 1, 100));
        }
        let s = State { playing: false, percent: 0, loudest: 100, sent: None, pressed: None, file: None };
        for p in 0..=100 {
            assert_eq!(s.percent_at(at(p, 100)), p);
        }
        assert_eq!(s.percent_at(0), 100); // past the limit
        assert_eq!(s.percent_at(255), 0);
    }

    #[test]
    fn status_as_in_tell() {
        let script = include_str!("../../linux/rootfs/tell").replace("\\\"", "\"");
        let text = view("$1", 9).replace('9', "$2");
        assert!(script.contains(text.trim_end()), "{text}");
    }

    #[test]
    fn events() {
        assert_eq!(volume_event("64 03 03 01 aa"), Some(0xaa));
        assert_eq!(volume_event("64 03 01 01 02"), None);
        assert_eq!(volume_event("227 02 00"), None);
    }
}
