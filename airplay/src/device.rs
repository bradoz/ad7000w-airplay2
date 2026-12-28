//! The sound output: the kernel's ALSA interface without alsa-lib (which would cost about half a megabyte of RAM).
//! 32-bit stereo in periods of 256 frames, the only ones the driver plays right (docs/main-board.md). `Device` counts
//! the frames it was given and measures when they play. `Playout` and the interface are zd1's (zd1-audio/device.rs,
//! MIT, Copyright (c) 2026 Alex Pawlowski).

use std::collections::VecDeque;
use std::io::Error;
use std::time::{Duration, Instant};

pub const PERIOD: usize = 256;

/// CLOCK_MONOTONIC in ns: the clock of shairplay's play times.
pub fn mono_ns() -> u64 {
    let mut t: libc::timespec = unsafe { std::mem::zeroed() };
    unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut t) };
    t.tv_sec as u64 * 1_000_000_000 + t.tv_nsec as u64
}

/// `n` frames at `rate`, in ns, exactly.
pub fn frames_ns(n: u64, rate: u32) -> i64 {
    let r = rate.max(1) as u64;
    ((n / r) * 1_000_000_000 + (n % r) * 1_000_000_000 / r) as i64
}

const PLAYOUT_WINDOW_NS: u64 = 1_500_000_000;

/// When frame 0 of the stream played, from each write's measurement. Every measurement is late by up to a period,
/// so the least of the last 1.5 s is the time. Those made while the buffer fills count only until there are others.
#[derive(Default)]
struct Playout {
    full: VecDeque<(u64, i64)>,
    filling: VecDeque<(u64, i64)>,
}

impl Playout {
    fn measure(&mut self, now: u64, delay: i64, written: u64, rate: u32, full: bool) -> i64 {
        let w = if full { &mut self.full } else { &mut self.filling };
        w.push_back((now, now as i64 + frames_ns(delay.max(0) as u64, rate) - frames_ns(written, rate)));
        while w.front().is_some_and(|m| now - m.0 > PLAYOUT_WINDOW_NS) {
            w.pop_front();
        }
        let w = if self.full.is_empty() { &self.filling } else { &self.full };
        w.iter().map(|m| m.1).min().unwrap()
    }

    fn reset(&mut self) {
        self.full.clear();
        self.filling.clear();
    }
}

// ---- the kernel's interface (include/sound/asound.h of 2.6.24, 32-bit) ----

#[repr(C)]
#[derive(Clone, Copy)]
struct Interval {
    min: u32,
    max: u32,
    flags: u32, // bit 2: whole numbers
}

#[repr(C)]
struct HwParams {
    flags: u32,
    masks: [[u32; 8]; 3], // access, format, subformat
    mres: [[u32; 8]; 5],
    intervals: [Interval; 12],
    ires: [Interval; 9],
    rmask: u32,
    cmask: u32,
    info: u32,
    msbits: u32,
    rate_num: u32,
    rate_den: u32,
    fifo_size: usize,
    reserved: [u8; 64],
}

#[repr(C)]
struct SwParams {
    tstamp_mode: i32,
    period_step: u32,
    sleep_min: u32,
    avail_min: usize,
    xfer_align: usize,
    start_threshold: usize,
    stop_threshold: usize,
    silence_threshold: usize,
    silence_size: usize,
    boundary: usize,
    reserved: [u8; 64],
}

#[repr(C)]
struct Transfer {
    result: isize,
    buf: *const i32,
    frames: usize,
}

const fn request(dir: u32, nr: u32, size: usize) -> u32 {
    dir << 30 | (size as u32) << 16 | (b'A' as u32) << 8 | nr
}
const HW_PARAMS: u32 = request(3, 0x11, size_of::<HwParams>());
const SW_PARAMS: u32 = request(3, 0x13, size_of::<SwParams>());
const DELAY: u32 = request(2, 0x21, size_of::<isize>());
const PREPARE: u32 = request(0, 0x40, 0);
const RESET: u32 = request(0, 0x41, 0);
const WRITEI: u32 = request(1, 0x50, size_of::<Transfer>());

const NODE: &std::ffi::CStr = c"/dev/snd/pcmC0D0p";

pub struct Device {
    fd: libc::c_int,
    pub rate: u32,
    /// Every frame the device was given, silence included.
    pub frames: u64,
    running: bool, // the driver starts on the first write
    playout: Playout,
    full: i64,
}

impl Device {
    fn ioctl<T>(&self, req: u32, arg: *mut T) -> Result<(), Error> {
        loop {
            if unsafe { libc::ioctl(self.fd, req as _, arg) } == 0 {
                return Ok(());
            }
            let e = Error::last_os_error();
            if e.raw_os_error() != Some(libc::EINTR) {
                return Err(e);
            }
        }
    }

    fn command(&self, req: u32) -> Result<(), Error> {
        self.ioctl(req, std::ptr::null_mut::<u8>())
    }

    pub fn open(rate: u32, periods: usize) -> Result<Device, Error> {
        let fd = unsafe { libc::open(NODE.as_ptr(), libc::O_WRONLY | libc::O_NONBLOCK | libc::O_CLOEXEC) };
        if fd < 0 {
            return Err(Error::last_os_error());
        }
        unsafe { libc::fcntl(fd, libc::F_SETFL, 0) }; // writes wait; only the open must not
        let buffer = PERIOD * periods;
        let dev = Device {
            fd,
            rate,
            frames: 0,
            running: false,
            playout: Playout::default(),
            full: buffer as i64 - 2 * PERIOD as i64,
        };
        let mut hw: HwParams = unsafe { std::mem::zeroed() };
        hw.masks[0][0] = 1 << 3; // interleaved, written
        hw.masks[1][0] = 1 << 10; // S32_LE
        hw.masks[2][0] = 1;
        hw.intervals = [Interval { min: 0, max: u32::MAX, flags: 0 }; 12];
        for (i, v) in [(2, 2), (3, rate), (5, PERIOD as u32), (7, periods as u32)] {
            hw.intervals[i] = Interval { min: v, max: v, flags: 4 };
        }
        hw.rmask = u32::MAX;
        dev.ioctl(HW_PARAMS, &mut hw)?;
        // an underrun is the hardware two periods past us, not an empty buffer (the output's faded flush needs that)
        let mut sw: SwParams = unsafe { std::mem::zeroed() };
        sw.period_step = 1;
        sw.avail_min = PERIOD;
        sw.xfer_align = 1;
        sw.start_threshold = 1;
        sw.stop_threshold = buffer + 2 * PERIOD;
        dev.ioctl(SW_PARAMS, &mut sw)?;
        dev.command(PREPARE)?;
        Ok(dev)
    }

    /// As `open`, retried for up to 3 s.
    pub fn open_retry(rate: u32, periods: usize) -> Option<Device> {
        let t = Instant::now();
        loop {
            match Device::open(rate, periods) {
                Ok(d) => return Some(d),
                Err(e) if t.elapsed() > Duration::from_secs(3) => {
                    tracing::warn!(rate, %e, "can't open the output");
                    return None;
                }
                Err(_) => std::thread::sleep(Duration::from_millis(100)),
            }
        }
    }

    /// Frames written and not yet played, while the device runs.
    pub fn delay(&self) -> Option<i64> {
        let mut d: isize = 0;
        (self.running && self.ioctl(DELAY, &mut d).is_ok()).then_some(d as i64)
    }

    /// Forget what is queued and not yet played.
    pub fn reset(&self) -> Result<(), Error> {
        self.command(RESET)
    }

    /// When frame 0 of the stream played, with this write's measurement (`delay` read at `now`) taken in.
    pub fn start_ns(&mut self, now: u64, delay: Option<i64>) -> Option<i64> {
        delay.map(|d| self.playout.measure(now, d, self.frames, self.rate, d >= self.full))
    }

    /// Interleaved stereo frames to the device, waiting while its buffer is full: Some(frames written), or None for
    /// an underrun it recovered from; Err: open it again.
    pub fn write(&mut self, buf: &[i32]) -> Result<Option<usize>, Error> {
        let mut t = Transfer { result: 0, buf: buf.as_ptr(), frames: buf.len() / 2 };
        match self.ioctl(WRITEI, &mut t) {
            Ok(()) => {
                self.running = true;
                self.frames += t.result as u64;
                Ok(Some(t.result as usize))
            }
            Err(e) => {
                tracing::debug!(%e, "underrun");
                self.playout.reset();
                self.running = false;
                self.command(PREPARE)?;
                Ok(None)
            }
        }
    }
}

impl Drop for Device {
    fn drop(&mut self) {
        unsafe { libc::close(self.fd) };
    }
}
