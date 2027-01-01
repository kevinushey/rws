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
use std::collections::BTreeSet;

pub fn unproved(body: &str, asked: &FxHashSet<usize>, seconds: f64) -> BTreeSet<usize> {
    let text = ir::clean(body);
    let entry = ir::entry_label(&text);
    let code = ir::Code::new(&text, &entry);
    proof::Proof::new(&code).unproved(asked, seconds)
}
