//! Prove that a failure block cannot be reached. A polynomial is a
//! constraint, a row list a conjunction, Ways a disjunction of such lists,
//! and Facts a conjunction of Ways. In particular [] and [[]] have
//! opposite meanings for Ways.
mod cases;
mod facts;
mod loops;
mod search;
mod values;

use crate::integer::Int;
use crate::ir::{Code, End};
use crate::poly::{num, var, Atom, Mono, Poly};
use crate::solver::{self, Example};
use rustc_hash::{FxHashMap as Map, FxHashSet as Set};
use std::collections::BTreeSet;
use std::time::Instant;

type Rows = Vec<Poly>;
type Ways = Vec<Rows>;
type Facts = Vec<Ways>;
type Atoms = BTreeSet<Atom>;
type Values = Map<Atom, Poly>;
type Moved<'a> = Map<&'a str, Atom>;

// Exceeding any of these limits leaves an obligation open.
const ROUNDS: usize = 4;
const WORK: usize = 1000;
const CASES: usize = 24;
const LOOPS: usize = 2;
const EXAMPLES: usize = 40;
const DEPTH: usize = 3;
// Ways into a block, for a proof by each of them where no register differs.
const JOINS: usize = 4;

#[derive(Copy, Clone, Hash, PartialEq, Eq)]
enum Key<'a> {
    Value(&'a str),
    Beside(&'a str),
    Facts(&'a str),
    Condition(&'a str, bool),
    Over,
}

#[derive(Clone)]
enum Answer {
    Value(Poly),
    Facts(Facts),
    Ways(Ways),
}

#[derive(Default)]
struct Layer<'a> {
    values: Map<&'a str, Poly>,
    beside: Map<&'a str, Rows>,
    around: Map<&'a str, Atoms>,
    facts: Map<&'a str, Facts>,
    stays: Map<&'a str, Facts>,
    partial: Map<Key<'a>, Vec<(Set<Key<'a>>, usize, Answer)>>,
}

pub struct Proof<'a> {
    code: &'a Code<'a>,
    split: Map<&'a str, &'a str>,
    // Whether the proof at hand is by each way into a block.
    ways: bool,
    // How often a proof by the ways into a block failed there.
    missed: Map<&'a str, usize>,
    layers: Vec<Layer<'a>>,
    supposed: Map<&'a str, Facts>,
    multiples: Map<&'a str, Facts>,
    busy: Set<Key<'a>>,
    met: Set<Key<'a>>,
    work: usize,
    answers: Map<(bool, Rows), bool>,
    examples: Vec<Example>,
    start: Instant,
    seconds: f64,
    late: bool,
}

impl<'a> Proof<'a> {
    pub fn new(code: &'a Code<'a>) -> Self {
        Self {
            code,
            split: Map::default(),
            ways: false,
            missed: Map::default(),
            layers: vec![Layer::default()],
            supposed: Map::default(),
            multiples: Map::default(),
            busy: Set::default(),
            met: Set::default(),
            work: WORK,
            answers: Map::default(),
            examples: vec![],
            start: Instant::now(),
            seconds: f64::INFINITY,
            late: false,
        }
    }

    fn layer(&mut self) -> &mut Layer<'a> {
        self.layers.last_mut().unwrap()
    }

    // A recursive query can stop at an unfinished dependency. Reuse that
    // partial answer only while the same dependencies remain unfinished.
    fn once(
        &mut self,
        key: Key<'a>,
        depth: usize,
        find: impl FnOnce(&mut Self) -> Answer,
    ) -> Answer {
        if let Some(entries) = self.layers.last().unwrap().partial.get(&key) {
            for (met, least, result) in entries {
                if *least <= depth && met.is_subset(&self.busy) {
                    self.met.extend(met);
                    return result.clone();
                }
            }
        }
        let outer = std::mem::take(&mut self.met);
        let result = find(self);
        self.met.remove(&key);
        if !self.met.contains(&Key::Over) {
            let entry = (self.met.clone(), depth, result.clone());
            self.layer().partial.entry(key).or_default().push(entry);
        }
        self.met.extend(outer);
        result
    }

    fn contradicts(&mut self, constraints: &[Poly], multiply: bool) -> bool {
        if self.work == 0 {
            self.met.insert(Key::Over);
            return false;
        }
        self.work -= 1;
        self.answer(constraints, multiply)
    }

    fn answer(&mut self, constraints: &[Poly], multiply: bool) -> bool {
        if self.start.elapsed().as_secs_f64() > self.seconds {
            self.late = true;
            return false;
        }
        let mut key = constraints.to_vec();
        key.sort_unstable();
        key.dedup();
        let key = (multiply, key);
        if let Some(&answer) = self.answers.get(&key) {
            return answer;
        }
        let mut extra;
        let rows = if multiply {
            extra = constraints.to_vec();
            extra.extend(Self::products(constraints));
            &extra[..]
        } else {
            constraints
        };
        let answer = if let Some(i) = self.examples.iter().position(|e| solver::meets(e, rows)) {
            self.examples[..=i].rotate_right(1);
            false
        } else {
            solver::contradicts(rows, &mut self.examples)
        };
        self.examples.truncate(EXAMPLES);
        self.answers.insert(key, answer);
        answer
    }

    pub fn unproved(&mut self, asked: &Set<usize>, seconds: f64) -> BTreeSet<usize> {
        self.start = Instant::now();
        self.seconds = seconds;
        let mut left = BTreeSet::new();
        for (&name, block) in &self.code.blocks {
            if !self.code.above.contains_key(name) {
                continue;
            }
            for &test in &block.tests {
                if !asked.contains(&test) || left.contains(&test) {
                    continue;
                }
                let proved = !self.late && self.never(name);
                if !proved || self.late {
                    left.insert(test);
                }
            }
        }
        left
    }

    fn never(&mut self, name: &'a str) -> bool {
        if name == self.code.order[0] {
            return false;
        }
        for &before in &self.code.blocks[name].incoming {
            if !self.code.above.contains_key(before) {
                continue;
            }
            self.busy.clear();
            self.met.clear();
            self.work = WORK;
            let ways = self.edge(before, name, 0);
            let mut facts = self.facts(before, 0);
            facts.extend(self.differences(&ways, &facts, &[]));
            if !self.impossible(&[ways], &facts, before, 0) {
                return false;
            }
        }
        true
    }
}
