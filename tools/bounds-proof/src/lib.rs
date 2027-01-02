//! Bounds checking for the rws C library.
mod integer;
#[macro_use]
mod ir;

pub mod driver;
mod instrument;
mod poly;
mod proof;
mod solver;

use rustc_hash::FxHashSet;
use std::cell::RefCell;
use std::collections::BTreeSet;

// One per function, shared by the different stages of its proof.
#[derive(Default)]
struct Limits(RefCell<BTreeSet<&'static str>>);

impl Limits {
    fn hit(&self, name: &'static str) {
        self.0.borrow_mut().insert(name);
    }
}

pub fn unproved(body: &str, asked: &FxHashSet<usize>, seconds: f64) -> BTreeSet<usize> {
    prove(body, asked, seconds, &Limits::default())
}

fn prove(body: &str, asked: &FxHashSet<usize>, seconds: f64, limits: &Limits) -> BTreeSet<usize> {
    let text = ir::clean(body);
    let entry = ir::entry_label(&text);
    let code = ir::Code::new(&text, &entry);
    proof::Proof::new(&code, limits).unproved(asked, seconds)
}
