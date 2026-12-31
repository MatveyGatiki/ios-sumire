//! C ABI for the sole built-in output. Neither callback waits for the other.
#![cfg_attr(not(test), no_std)]
#![deny(unsafe_op_in_unsafe_fn)]

use core::cell::UnsafeCell;
use core::sync::atomic::{AtomicBool, Ordering};
use sumire_pcm::{Packed, Reader, SumireOutput, Writer};

const MAX: u32 = 4096;

#[cfg(not(test))]
#[panic_handler]
fn panic(_: &core::panic::PanicInfo<'_>) -> ! {
    extern "C" {
        fn abort() -> !;
    }
    // SAFETY: provided by libSystem. Do not unwind through HAL callbacks.
    unsafe { abort() }
}

// Every callback gets at most one attempt. WriteMix can be called from
// multiple threads, but heapless requires exclusive access to each end.
struct Port<T> {
    busy: AtomicBool,
    value: UnsafeCell<Option<T>>,
}

// SAFETY: access is limited to try_with. The closure cannot retain its
// borrow. Successful acquisition pairs with the previous release.
unsafe impl<T: Send> Sync for Port<T> {}

impl<T> Port<T> {
    const fn empty() -> Self {
        Self {
            busy: AtomicBool::new(false),
            value: UnsafeCell::new(None),
        }
    }

    fn try_with(&self, use_port: impl FnOnce(&mut Option<T>) -> u32) -> u32 {
        if self
            .busy
            .compare_exchange(false, true, Ordering::Acquire, Ordering::Relaxed)
            .is_err()
        {
            return 0;
        }
        // SAFETY: this callback holds the sole borrow until release.
        let result = use_port(unsafe { &mut *self.value.get() });
        self.busy.store(false, Ordering::Release);
        result
    }
}

static TX: Port<Writer<'static>> = Port::empty();
static RX: Port<Reader<'static>> = Port::empty();
static RUNNING: AtomicBool = AtomicBool::new(false);

#[no_mangle]
pub extern "C" fn sumire_pcm_open() -> u32 {
    TX.try_with(|tx| {
        RX.try_with(|rx| {
            if RUNNING.load(Ordering::Acquire) {
                return 0;
            }
            if let Some(reader) = rx {
                reader.discard();
            } else {
                static mut QUEUE: SumireOutput = SumireOutput::new();
                // SAFETY: both ports are exclusively held. Only the first
                // open borrows QUEUE. Both endpoints live until process exit.
                let storage = &raw mut QUEUE;
                let (w, r) = unsafe { (&mut *storage).split() };
                *tx = Some(w);
                *rx = Some(r);
            }
            RUNNING.store(true, Ordering::Release);
            1
        })
    })
}

#[no_mangle]
pub extern "C" fn sumire_pcm_close() {
    RUNNING.store(false, Ordering::Release);
}

/// # Safety
/// For a non-null pointer and a valid count, input must reference 8 * frames
/// initialized bytes, readable and unchanged for the duration of the call.
#[no_mangle]
pub unsafe extern "C" fn sumire_pcm_write(input: *const u8, frames: u32) -> u32 {
    if input.is_null() || !(1..=MAX).contains(&frames) {
        return 0;
    }
    TX.try_with(|tx| {
        if !RUNNING.load(Ordering::Acquire) {
            return 0;
        }
        let Some(tx) = tx else { return 0 };
        // SAFETY: length is bounded and the byte arrays need no alignment.
        let block =
            unsafe { core::slice::from_raw_parts(input.cast::<[u8; 8]>(), frames as usize) };
        if tx.write_native(block).is_ok() {
            frames
        } else {
            0
        }
    })
}

/// # Safety
/// For a non-null pointer and a valid count, output must exclusively own
/// 4 * frames writable bytes for the duration of the call.
#[no_mangle]
pub unsafe extern "C" fn sumire_pcm_render(output: *mut u8, frames: u32, master: f32) -> u32 {
    if output.is_null() || !(1..=MAX).contains(&frames) {
        return 0;
    }
    // SAFETY: output may be uninitialized. Establish a silent block before
    // forming a mutable slice. A competing caller also gets only silence.
    unsafe { output.write_bytes(0, frames as usize * 4) };
    RX.try_with(|rx| {
        if !RUNNING.load(Ordering::Acquire) {
            return 0;
        }
        let Some(rx) = rx else { return 0 };
        // SAFETY: Packed is an array of four bytes with alignment one.
        let block =
            unsafe { core::slice::from_raw_parts_mut(output.cast::<Packed>(), frames as usize) };
        rx.render(block, master) as u32
    })
}
