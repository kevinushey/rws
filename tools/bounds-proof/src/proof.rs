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
use crate::Limits;
use rustc_hash::{FxHashMap as Map, FxHashSet as Set};
use std::collections::BTreeSet;
use std::rc::Rc;
use std::time::Instant;

type Rows = Vec<Poly>;
type Ways = Vec<Rows>;
// A split usually changes just a few groups. Share the rest even when
// adding a fact to the list or replacing a register in another group.
type Facts = Vec<Rc<Ways>>;
type Atoms = BTreeSet<Atom>;
type Values = Map<Atom, Poly>;
type Moved<'a> = Map<&'a str, Atom>;

// Limits on the search for a proof.
const ROUNDS: usize = 4;
const WORK: usize = 1000;
const CASES: usize = 24;
const LOOPS: usize = 2;
const EXAMPLES: usize = 40;
// Bound the number of keys as well as the row references they retain.
const CACHE_ENTRIES: usize = 16_384;
const CACHE_ROWS: usize = 262_144;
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
    Facts(Rc<Facts>),
    Ways(Ways),
}

impl Answer {
    // Charge every retained vector slot, even when another cache shares
    // the same group. A large empty alternative still takes a slot.
    fn slots(&self) -> usize {
        fn ways(w: &Ways) -> usize {
            w.capacity() + w.iter().map(Vec::capacity).sum::<usize>()
        }
        match self {
            Self::Value(_) => 1,
            Self::Ways(w) => ways(w),
            Self::Facts(f) => f.capacity() + f.iter().map(|w| ways(w)).sum::<usize>(),
        }
    }
}

#[derive(Default)]
struct Layer<'a> {
    values: Map<&'a str, Poly>,
    beside: Map<&'a str, Rows>,
    around: Map<&'a str, Atoms>,
    facts: Map<&'a str, Rc<Facts>>,
    stays: Map<&'a str, Facts>,
    partial: Map<Key<'a>, Vec<(Set<Key<'a>>, usize, Answer)>>,
    partial_entries: usize,
    partial_slots: usize,
}

pub struct Proof<'a> {
    code: &'a Code<'a>,
    limits: &'a Limits,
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
    cache_rows: usize,
    scratch: Rows,
    pub profile: crate::Profile,
    examples: Vec<Example>,
    start: Instant,
    seconds: f64,
    late: bool,
}

impl<'a> Proof<'a> {
    pub fn new(code: &'a Code<'a>, limits: &'a Limits) -> Self {
        Self {
            code,
            limits,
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
            cache_rows: 0,
            scratch: Rows::new(),
            profile: crate::Profile::default(),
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
        // At top level value() and facts() cache the result themselves.
        let complete = self.busy.is_empty() && matches!(key, Key::Value(_) | Key::Facts(_));
        if !complete && !self.met.contains(&Key::Over) {
            // Loop assumptions create temporary layers. Share one budget
            // across all live layers and reclaim it when a layer is dropped.
            let entries: usize = self.layers.iter().map(|l| l.partial_entries).sum();
            let slots: usize = self.layers.iter().map(|l| l.partial_slots).sum();
            let cost = self.met.capacity() + result.slots();
            if entries >= CACHE_ENTRIES || cost > CACHE_ROWS - slots {
                self.limits.hit("partial cache");
            } else {
                let entry = (self.met.clone(), depth, result.clone());
                let layer = self.layer();
                layer.partial.entry(key).or_default().push(entry);
                layer.partial_entries += 1;
                layer.partial_slots += cost;
            }
        }
        self.met.extend(outer);
        result
    }

    fn contradicts(&mut self, constraints: &[Poly], multiply: bool) -> bool {
        if self.work == 0 {
            self.limits.hit("solver query");
            self.met.insert(Key::Over);
            return false;
        }
        self.work -= 1;
        self.answer(constraints, multiply)
    }

    fn answer(&mut self, constraints: &[Poly], multiply: bool) -> bool {
        if self.start.elapsed().as_secs_f64() > self.seconds {
            self.limits.hit("time");
            self.late = true;
            return false;
        }
        // Reuse the lookup buffer on hits, without keeping any polynomials
        // alive in it. A miss can move the allocation into the cache.
        let mut rows = std::mem::take(&mut self.scratch);
        rows.extend_from_slice(constraints);
        rows.sort_unstable();
        rows.dedup();
        let mut key = (multiply, rows);
        if let Some(&answer) = self.answers.get(&key) {
            self.profile.hits += 1;
            key.1.clear();
            if key.1.capacity() <= CACHE_ROWS {
                self.scratch = key.1;
            }
            return answer;
        }
        self.profile.misses += 1;
        let mut extra;
        let rows = if multiply {
            extra = constraints.to_vec();
            extra.extend(self.products(constraints));
            &extra[..]
        } else {
            constraints
        };
        let answer = if let Some(i) = self.examples.iter().position(|e| solver::meets(e, rows)) {
            self.examples[..=i].rotate_right(1);
            false
        } else {
            solver::contradicts(rows, &mut self.examples, self.limits)
        };
        self.examples.truncate(EXAMPLES);
        // Compact only retained keys. Charge the actual allocation even
        // if the allocator cannot shrink it to the deduplicated length.
        if key.1.len() > CACHE_ROWS {
            self.limits.hit("answer cache");
            return answer;
        }
        key.1.shrink_to_fit();
        let cost = key.1.capacity();
        if self.answers.len() == CACHE_ENTRIES || cost > CACHE_ROWS - self.cache_rows {
            self.limits.hit("answer cache");
            if cost > CACHE_ROWS {
                return answer;
            }
            self.profile.resets += 1;
            self.answers.clear();
            self.cache_rows = 0;
        }
        self.cache_rows += cost;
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
            let extra = self.differences(&ways, &facts, &[]);
            if !extra.is_empty() {
                Rc::make_mut(&mut facts).extend(extra);
            }
            if !self.impossible(&[ways], &facts, before, 0) {
                return false;
            }
        }
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn large_product_stays_symbolic() {
        // The product exceeds the degree limit. Both x = 0 and x = 1
        // are possible, so neither path can be ruled out.
        let body = include_str!("../tests/fixtures/power.ll");
        let limits = Limits::default();
        let asked = Set::from_iter([1, 2]);
        let (left, _) = crate::prove(body, &asked, f64::INFINITY, &limits);
        assert_eq!(left, BTreeSet::from([1, 2]));
        assert!(limits.0.borrow().contains("polynomial"));
    }

    #[test]
    fn cache_stops_growing() {
        let code = Code::default();
        let limits = Limits::default();
        let mut proof = Proof::new(&code, &limits);
        for i in 0..CACHE_ENTRIES {
            assert!(proof.answer(&[num(-1 - i as i128)], false));
        }
        assert_eq!(proof.answers.len(), CACHE_ENTRIES);
        assert!(!proof.answer(&[num(1)], false));
        assert_eq!(proof.answers.len(), 1);
        assert_eq!(proof.cache_rows, 1);
        assert_eq!(proof.profile.resets, 1);
        assert!(limits.0.borrow().contains("answer cache"));
    }

    #[test]
    fn cache_compacts_keys_and_reuses_lookups() {
        let code = Code::default();
        let limits = Limits::default();
        let mut proof = Proof::new(&code, &limits);
        assert!(proof.answer(&vec![num(-1); CACHE_ROWS + 1], false));
        assert_eq!(proof.cache_rows, 1);
        assert!(proof.answer(&[num(-1), num(-1)], false));
        let buffer = proof.scratch.as_ptr();
        assert!(proof.answer(&[num(-1)], false));
        assert!(proof.scratch.is_empty());
        assert_eq!(proof.scratch.as_ptr(), buffer);
        assert!(proof.answer(&[num(-1)], true));
        assert_eq!(proof.profile.hits, 2);
        assert_eq!(proof.profile.misses, 2);
        assert_eq!(proof.cache_rows, 2);
        assert!(limits.0.borrow().is_empty());
    }

    #[test]
    fn oversized_key_does_not_evict_other_answers() {
        let code = Code::default();
        let limits = Limits::default();
        let mut proof = Proof::new(&code, &limits);
        assert!(proof.answer(&[num(-1)], false));
        let large: Rows = (0..=CACHE_ROWS).map(|n| num(-1 - n as i128)).collect();
        assert!(proof.answer(&large, false));
        assert!(limits.0.borrow().contains("answer cache"));
        assert_eq!(proof.cache_rows, 1);
        assert_eq!(proof.profile.resets, 0);
        assert!(proof.answer(&[num(-1)], false));
        assert_eq!(proof.profile.hits, 1);

        // A key that just fits has to displace all the old entries.
        assert!(proof.answer(&large[..CACHE_ROWS], false));
        assert_eq!(proof.answers.len(), 1);
        assert_eq!(proof.cache_rows, CACHE_ROWS);
        assert_eq!(proof.profile.resets, 1);
    }

    #[test]
    fn partial_budget_is_shared_across_layers() {
        let code = Code::default();
        let limits = Limits::default();
        let mut proof = Proof::new(&code, &limits);
        let key = Key::Condition("%x", true);
        let large = |_: &mut Proof| Answer::Ways(vec![vec![num(0); CACHE_ROWS - 1]]);
        proof.once(key, 0, large);
        assert_eq!(proof.layer().partial_slots, CACHE_ROWS);
        proof.layers.push(Layer::default());
        let small = |_: &mut Proof| Answer::Ways(vec![vec![num(1)]]);
        let Answer::Ways(result) = proof.once(key, 0, small) else {
            unreachable!()
        };
        assert_eq!(result, vec![vec![num(1)]]);
        assert!(proof.layer().partial.is_empty());
        assert!(limits.0.borrow().contains("partial cache"));
        proof.layers.pop();
        proof.once(key, 0, |_| panic!("expected a cache hit"));
    }
}
