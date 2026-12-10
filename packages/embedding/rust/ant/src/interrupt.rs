use std::ptr;
use std::sync::{Arc, Mutex, MutexGuard};

use crate::sys;

struct Target(*mut sys::ant_t);

unsafe impl Send for Target {}

#[derive(Clone)]
pub struct InterruptHandle {
    target: Arc<Mutex<Target>>,
}

impl InterruptHandle {
    pub(crate) fn new() -> InterruptHandle {
        InterruptHandle { target: Arc::new(Mutex::new(Target(ptr::null_mut()))) }
    }

    fn lock(&self) -> MutexGuard<'_, Target> {
        self.target.lock().unwrap_or_else(|poisoned| poisoned.into_inner())
    }

    pub(crate) fn attach(&self, raw: *mut sys::ant_t) {
        self.lock().0 = raw;
    }

    pub(crate) fn detach(&self) {
        self.lock().0 = ptr::null_mut();
    }

    pub fn interrupt(&self) -> bool {
        let target = self.lock();
        if target.0.is_null() {
            return false;
        }
        unsafe { sys::Ant_Embed_Interrupt(target.0) };
        true
    }

    pub fn is_alive(&self) -> bool {
        !self.lock().0.is_null()
    }
}

impl std::fmt::Debug for InterruptHandle {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("InterruptHandle").field("alive", &self.is_alive()).finish()
    }
}
