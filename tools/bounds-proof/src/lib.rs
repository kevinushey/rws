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
use std::time::Duration;

/// Work done for one function, including any repeated proof passes.
#[derive(Default)]
pub struct Profile {
    pub runs: usize,
    pub elapsed: Duration,
    pub hits: usize,
    pub misses: usize,
    pub resets: usize,
}

impl std::ops::AddAssign for Profile {
    fn add_assign(&mut self, other: Self) {
        self.runs += other.runs;
        self.elapsed += other.elapsed;
        self.hits += other.hits;
        self.misses += other.misses;
        self.resets += other.resets;
    }
}

// One per function, shared by the different stages of its proof.
#[derive(Default)]
struct Limits(RefCell<BTreeSet<&'static str>>);

impl Limits {
    fn hit(&self, name: &'static str) {
        self.0.borrow_mut().insert(name);
    }
}

pub fn unproved(body: &str, asked: &FxHashSet<usize>, seconds: f64) -> BTreeSet<usize> {
    prove(body, asked, seconds, &Limits::default()).0
}

fn prove(
    body: &str,
    asked: &FxHashSet<usize>,
    seconds: f64,
    limits: &Limits,
) -> (BTreeSet<usize>, Profile) {
    let text = ir::clean(body);
    let entry = ir::entry_label(&text);
    let code = ir::Code::new(&text, &entry);
    let mut proof = proof::Proof::new(&code, limits);
    let left = proof.unproved(asked, seconds);
    (left, proof.profile)
}
