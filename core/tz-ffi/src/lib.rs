//! C++ bridge for the Qt app.
//!
//! Shape (the ZapFast Command/Event/Waker pattern, adapted for C++):
//! - The core runs on its own tokio runtime threads and never calls into C++
//!   except through the *wake* callback.
//! - Events are queued; the first event after a drain calls `wake` once
//!   (coalesced), and the UI thread then drains with `poll_events()`.
//! - Everything crossing the boundary is an owned value (no borrowed Rust
//!   data, no C++ callbacks holding Rust references).
// SPDX-License-Identifier: GPL-3.0-or-later

use std::ffi::c_void;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex, OnceLock};
use std::time::{Duration, Instant};

use crossbeam_queue::SegQueue;

#[cxx::bridge(namespace = "tz")]
mod ffi {
    /// One event for the UI. Kinds are numbered so the UI can switch on them;
    /// payloads are ids, and the UI re-queries the store for what it shows.
    #[derive(Debug, Clone)]
    struct Event {
        kind: u32,
        account: u32,
        chat: String,
        id: String,
        /// Emission time on the shared monotonic clock (`monotonic_ns`).
        emitted_ns: u64,
    }

    extern "Rust" {
        type Core;

        /// Starts the core runtime. `wake_fn(wake_ctx)` is called from a core
        /// thread whenever events become available after a drain.
        unsafe fn core_start(wake_fn: usize, wake_ctx: usize) -> Box<Core>;
        /// Drains up to `max` pending events (UI thread).
        fn poll_events(self: &Core, max: usize) -> Vec<Event>;
        /// E3 stress source: emit `count` events at `per_second`.
        fn stress(self: &Core, count: u64, per_second: u64);
        fn events_emitted(self: &Core) -> u64;
        fn wakes_sent(self: &Core) -> u64;
        fn shutdown(self: &mut Core);

        /// Monotonic nanoseconds since process start, shared by both sides.
        fn monotonic_ns() -> u64;
    }
}

use ffi::Event;

type WakeFn = unsafe extern "C" fn(*mut c_void);

fn epoch() -> Instant {
    static EPOCH: OnceLock<Instant> = OnceLock::new();
    *EPOCH.get_or_init(Instant::now)
}

fn monotonic_ns() -> u64 {
    epoch().elapsed().as_nanos() as u64
}

struct Waker {
    func: WakeFn,
    ctx: usize,
    pending: AtomicBool,
    sent: AtomicU64,
}

impl Waker {
    fn wake(&self) {
        if !self.pending.swap(true, Ordering::AcqRel) {
            self.sent.fetch_add(1, Ordering::Relaxed);
            // SAFETY: the C++ side guarantees `func(ctx)` stays valid until
            // `shutdown()` returns, and the callback is thread-safe.
            unsafe { (self.func)(self.ctx as *mut c_void) }
        }
    }
}

struct Shared {
    queue: SegQueue<Event>,
    waker: Waker,
    emitted: AtomicU64,
}

impl Shared {
    fn emit(&self, event: Event) {
        self.queue.push(event);
        self.emitted.fetch_add(1, Ordering::Relaxed);
        self.waker.wake();
    }
}

pub struct Core {
    shared: Arc<Shared>,
    runtime: Mutex<Option<tokio::runtime::Runtime>>,
}

unsafe fn core_start(wake_fn: usize, wake_ctx: usize) -> Box<Core> {
    epoch();
    // SAFETY: caller passes a valid `void (*)(void*)` as an integer.
    let func: WakeFn = unsafe { std::mem::transmute::<usize, WakeFn>(wake_fn) };
    let runtime = tokio::runtime::Builder::new_multi_thread()
        .worker_threads(2)
        .thread_name("tz-core")
        .enable_all()
        .build()
        .expect("tokio runtime");
    Box::new(Core {
        shared: Arc::new(Shared {
            queue: SegQueue::new(),
            waker: Waker { func, ctx: wake_ctx, pending: AtomicBool::new(false), sent: AtomicU64::new(0) },
            emitted: AtomicU64::new(0),
        }),
        runtime: Mutex::new(Some(runtime)),
    })
}

impl Core {
    fn poll_events(&self, max: usize) -> Vec<Event> {
        // Clear before draining: an event pushed during the drain re-arms the
        // wake, so nothing can be stranded in the queue.
        self.shared.waker.pending.store(false, Ordering::Release);
        let mut out = Vec::with_capacity(max.min(self.shared.queue.len()));
        while out.len() < max {
            match self.shared.queue.pop() {
                Some(e) => out.push(e),
                None => break,
            }
        }
        if !self.shared.queue.is_empty() {
            self.shared.waker.wake();
        }
        out
    }

    fn stress(&self, count: u64, per_second: u64) {
        let shared = self.shared.clone();
        let guard = self.runtime.lock().unwrap();
        let Some(rt) = guard.as_ref() else { return };
        rt.spawn(async move {
            let period = Duration::from_nanos(1_000_000_000 / per_second.max(1));
            let mut tick = tokio::time::interval(period);
            tick.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Burst);
            for i in 0..count {
                tick.tick().await;
                shared.emit(Event {
                    kind: 1,
                    account: 1,
                    chat: "e3@s.whatsapp.net".to_owned(),
                    id: format!("E3-{i}"),
                    emitted_ns: monotonic_ns(),
                });
            }
        });
    }

    fn events_emitted(&self) -> u64 {
        self.shared.emitted.load(Ordering::Relaxed)
    }

    fn wakes_sent(&self) -> u64 {
        self.shared.waker.sent.load(Ordering::Relaxed)
    }

    fn shutdown(&mut self) {
        if let Some(rt) = self.runtime.lock().unwrap().take() {
            rt.shutdown_timeout(Duration::from_secs(3));
        }
    }
}

impl Drop for Core {
    fn drop(&mut self) {
        self.shutdown();
    }
}
