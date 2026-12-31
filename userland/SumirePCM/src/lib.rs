//! User-space transport for stereo 48 kHz, native Float32 to packed S16_LE.
//! All buffers are caller owned. Only the playback side applies the master gain.
#![no_std]
#![forbid(unsafe_code)]

use heapless::spsc::{Consumer, Producer, Queue};

pub const RATE: usize = 48_000;
pub const FADE_FRAMES: usize = RATE / 200;
pub type Stereo = [f32; 2];
pub type Packed = [u8; 4];

/// The heapless queue reserves one slot. Both ends are exclusive borrows.
pub struct Output<const N: usize>(Queue<Stereo, N>);
pub type SumireOutput = Output<4097>;

impl<const N: usize> Output<N> {
    pub const fn new() -> Self {
        Self(Queue::new())
    }

    /// Starting a new stream discards any tail from the previous stream.
    pub fn split(&mut self) -> (Writer<'_>, Reader<'_>) {
        while self.0.dequeue().is_some() {}
        let (tx, rx) = self.0.split();
        (
            Writer(tx),
            Reader {
                rx,
                gain: Gain::default(),
            },
        )
    }
}

impl<const N: usize> Default for Output<N> {
    fn default() -> Self {
        Self::new()
    }
}

pub struct Writer<'a>(Producer<'a, Stereo>);

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Full;

impl Writer<'_> {
    /// Reject a whole callback on overflow. Only this producer can reduce free space.
    pub fn write(&mut self, block: &[Stereo]) -> Result<(), Full> {
        self.enqueue(block.iter().copied())
    }

    /// Packed native Float32, including buffers without float alignment.
    pub fn write_native(&mut self, block: &[[u8; 8]]) -> Result<(), Full> {
        self.enqueue(block.iter().map(|&[a, b, c, d, e, f, g, h]| {
            [
                f32::from_ne_bytes([a, b, c, d]),
                f32::from_ne_bytes([e, f, g, h]),
            ]
        }))
    }

    fn enqueue(&mut self, frames: impl ExactSizeIterator<Item = Stereo>) -> Result<(), Full> {
        if frames.len() > self.0.capacity() - self.0.len() {
            return Err(Full);
        }
        for frame in frames {
            self.0.enqueue(frame).map_err(|_| Full)?;
        }
        Ok(())
    }
}

#[derive(Default)]
struct Gain {
    level: f32,
    value: f32,
    goal: f32,
    step: f32,
    left: usize,
}

impl Gain {
    fn set(&mut self, level: f32) {
        if !level.is_finite() || !(0.0..=1.0).contains(&level) || level == 0.0 {
            *self = Self::default();
        } else if self.level != level {
            self.level = level;
            // OP2NullAudio exposes -96..0 dB. Gain zero is a hard mute.
            self.goal = libm::powf(10.0, (level - 1.0) * (96.0 / 20.0));
            self.step = (self.goal - self.value) / FADE_FRAMES as f32;
            self.left = FADE_FRAMES;
        }
    }

    fn advance(&mut self) -> f32 {
        if self.left != 0 {
            self.left -= 1;
            self.value = if self.left == 0 {
                self.goal
            } else {
                self.value + self.step
            };
        }
        self.value
    }
}

fn pack([left, right]: Stereo, gain: f32) -> Packed {
    if !left.is_finite() || !right.is_finite() {
        return [0; 4];
    }
    let encode = |v: f32| {
        let scaled = v.clamp(-1.0, 1.0) * gain * 32768.0;
        (libm::roundf(scaled) as i16).to_le_bytes()
    };
    let [l0, l1] = encode(left);
    let [r0, r1] = encode(right);
    [l0, l1, r0, r1]
}

pub struct Reader<'a> {
    rx: Consumer<'a, Stereo>,
    gain: Gain,
}

impl Reader<'_> {
    /// Drop a previous stream's tail while the writer is idle.
    pub fn discard(&mut self) {
        for _ in 0..self.rx.len() {
            let _ = self.rx.dequeue();
        }
        self.gain = Gain::default();
    }

    /// Return the number of source frames consumed. The entire output is initialized.
    /// A gap ends the period, so a concurrent refill begins on the next callback.
    pub fn render(&mut self, output: &mut [Packed], master: f32) -> usize {
        self.gain.set(master);
        for i in 0..output.len() {
            let Some(frame) = self.rx.dequeue() else {
                output[i..].fill([0; 4]);
                self.gain = Gain::default();
                return i;
            };
            output[i] = pack(frame, self.gain.advance());
        }
        output.len()
    }
}
