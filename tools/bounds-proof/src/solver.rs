//! Eliminate equalities first, then pair lower and upper bounds. Treat
//! different monomials as independent nonnegative integers. This relaxation
//! may miss a proof but cannot establish a contradiction by itself.
use crate::integer::Int;
use crate::poly::{num, Mono, Poly, Terms};
use crate::Limits;
use indexmap::IndexMap;
use rustc_hash::{FxBuildHasher, FxHashMap};
use std::rc::Rc;

pub const LIMIT: usize = 120;
type Lines = IndexMap<Terms, Int, FxBuildHasher>;
pub type Example = FxHashMap<Mono, Int>;

fn evaluate(p: &Poly, values: &Example) -> Int {
    let mut acc = p.at.clone();
    for (m, c) in p.terms.iter() {
        if let Some(v) = values.get(m) {
            acc = &acc + &(c * v);
        }
    }
    acc
}

pub fn meets(values: &Example, constraints: &[Poly]) -> bool {
    constraints.iter().all(|p| evaluate(p, values) >= Int::ZERO)
}

// Reverse the elimination steps to get a potential witness for a later
// query. Always check it against the original constraints before reuse.
fn example(steps: Vec<(Mono, Vec<Poly>)>) -> Option<Example> {
    let mut values = Example::default();
    for (m, rows) in steps.into_iter().rev() {
        let mut least = Int::ZERO;
        let mut most: Option<Int> = None;
        for p in rows {
            let c = &p.terms[p.position(&m).unwrap()].1;
            let rest = evaluate(&p, &values);
            if *c > Int::ZERO {
                least = least.max(-&rest.floor(c));
            } else {
                let bound = rest.floor(&-c);
                most = Some(if let Some(n) = most {
                    n.min(bound)
                } else {
                    bound
                });
            }
        }
        if most.is_some_and(|n| n < least) {
            return None;
        }
        values.insert(m, least);
    }
    Some(values)
}

fn opposite(terms: &Terms) -> Terms {
    Rc::new(terms.iter().map(|(m, c)| (m.clone(), -c)).collect())
}

// Keep the strongest bound with these coefficients. Opposite bounds
// contradict one another as soon as their constants sum to a negative.
fn keep(p: Poly, lines: &mut Lines) -> bool {
    let Some(p) = p.tight() else { return true };
    if p.terms.is_empty() {
        return false;
    }
    if lines.get(&p.terms).is_some_and(|n| n <= &p.at) {
        return true;
    }
    if lines
        .get(&opposite(&p.terms))
        .is_some_and(|n| n + &p.at < Int::ZERO)
    {
        return false;
    }
    lines.insert(p.terms.clone(), p.at.clone());
    true
}

fn equality(lines: &Lines) -> Option<(Mono, Poly)> {
    for (terms, at) in lines {
        if *at == Int::ZERO && terms.iter().all(|(_, c)| *c < Int::ZERO) {
            return Some((terms[0].0.clone(), num(0)));
        }
        if lines.get(&opposite(terms)) != Some(&-at) {
            continue;
        }
        let unit = terms
            .iter()
            .enumerate()
            .filter(|(_, (_, c))| matches!(c, Int::Small(1 | -1)))
            .min_by_key(|(_, (m, _))| m.len());
        if let Some((i, (m, c))) = unit {
            let p = Poly::new(terms.clone(), at.clone());
            return Some((m.clone(), p.without(i).scale(&-c)));
        }
    }
    None
}

// The bounds of one monomial that a row gives with the bounds of the
// others in it, for a few rounds. A monomial is a nonnegative integer,
// so each bound is rounded to one. Pairing rows rounds only a row that
// is left with one monomial, and so can miss what this finds: from
// x <= 100 and 64y <= x, that y <= 1. False for a contradiction.
fn narrow(lines: &mut Lines) -> bool {
    const ROUNDS: usize = 3;
    const TERMS: usize = 6;
    let small = |n: &Int| match n {
        Int::Small(v) => Some(*v),
        _ => None,
    };
    let mut low = FxHashMap::<&Mono, i128>::default();
    let mut high = FxHashMap::<&Mono, i128>::default();
    let mut rows = vec![];
    for (terms, at) in lines.iter() {
        let Some(at) = small(at) else { continue };
        let numbers: Option<Vec<i128>> = terms.iter().map(|(_, c)| small(c)).collect();
        let Some(numbers) = numbers else { continue };
        if let [c] = numbers[..] {
            let m = &terms[0].0;
            if c > 0 {
                let least = -at.div_euclid(c);
                if least > 0 {
                    low.insert(m, least);
                }
            } else {
                high.insert(m, at.div_euclid(-c));
            }
        } else if numbers.len() <= TERMS {
            rows.push((terms, numbers, at));
        }
    }

    // A bound is worth a row of its own only where it was rounded, or
    // came of one that was: pairing rows finds the others.
    let mut rounded = rustc_hash::FxHashSet::<(&Mono, bool)>::default();
    let mut changed = Vec::<&Mono>::new();
    for _ in 0..ROUNDS {
        let before = changed.len();
        for (terms, numbers, at) in &rows {
            // The most that each term can be, where that is known.
            let mut most = Some(*at);
            let mut open = None;
            let mut several = false;
            let mut each = vec![];
            let mut sharp = false;
            for ((m, _), &c) in terms.iter().zip(numbers) {
                sharp |= rounded.contains(&(m, c < 0));
                let bound = if c > 0 {
                    high.get(m).copied()
                } else {
                    Some(low.get(m).copied().unwrap_or(0))
                };
                let term = bound.and_then(|b| b.checked_mul(c));
                match term {
                    Some(t) => most = most.and_then(|n| n.checked_add(t)),
                    None if bound.is_none() => {
                        several |= open.is_some();
                        open = Some(m);
                    }
                    None => most = None,
                }
                each.push(term);
            }
            let Some(most) = most else { continue };
            if several {
                continue;
            }
            for (((m, _), &c), term) in terms.iter().zip(numbers).zip(each) {
                if open.is_some_and(|o| o != m) {
                    continue;
                }
                // The row with every other term at its most.
                let rest = most - term.unwrap_or(0);
                let gained = sharp || rest.rem_euclid(c.abs()) != 0;
                if c > 0 {
                    let least = -rest.div_euclid(c);
                    if least > low.get(m).copied().unwrap_or(0) {
                        low.insert(m, least);
                        changed.push(m);
                        if gained {
                            rounded.insert((m, true));
                        }
                    }
                } else {
                    let bound = rest.div_euclid(-c);
                    if high.get(m).is_none_or(|&h| bound < h) {
                        high.insert(m, bound);
                        changed.push(m);
                        if gained {
                            rounded.insert((m, false));
                        }
                    }
                }
                if high
                    .get(m)
                    .is_some_and(|&h| h < low.get(m).copied().unwrap_or(0))
                {
                    return false;
                }
            }
        }
        if changed.len() == before {
            break;
        }
    }

    let mut found = vec![];
    let mut seen = rustc_hash::FxHashSet::default();
    for m in changed {
        if !seen.insert(m) {
            continue;
        }
        if let Some(&least) = low.get(m).filter(|_| rounded.contains(&(m, true))) {
            found.push(Poly::term(m.clone(), Int::ONE).minus(&Poly::constant(Int::Small(least))));
        }
        if let Some(&bound) = high.get(m).filter(|_| rounded.contains(&(m, false))) {
            found.push(Poly::constant(Int::Small(bound)).minus(&Poly::term(m.clone(), Int::ONE)));
        }
    }
    found.into_iter().all(|p| keep(p, lines))
}

pub fn contradicts(constraints: &[Poly], examples: &mut Vec<Example>, limits: &Limits) -> bool {
    let mut lines = Lines::default();
    let mut steps = Vec::new();
    for p in constraints {
        if !keep(p.clone(), &mut lines) {
            return true;
        }
    }
    if !narrow(&mut lines) {
        return true;
    }
    while !lines.is_empty() {
        let mut after = Lines::default();
        if let Some((one, instead)) = equality(&lines) {
            let eq = instead.minus(&Poly::term(one.clone(), Int::ONE));
            steps.push((one.clone(), vec![eq.neg(), eq]));
            if !keep(instead.clone(), &mut after) {
                return true;
            }
            for (terms, at) in lines {
                let mut p = Poly::new(terms, at);
                if let Some(i) = p.position(&one) {
                    p = p.without(i).add_scaled(&instead, &p.terms[i].1);
                }
                if !keep(p, &mut after) {
                    return true;
                }
            }
            lines = after;
            continue;
        }

        // Choose the variable that creates the fewest new constraints.
        // Its implicit lower bound of zero contributes one extra pairing.
        let mut counts = FxHashMap::<&Mono, (isize, isize)>::default();
        for terms in lines.keys() {
            for (m, c) in terms.iter() {
                let pair = counts.entry(m).or_default();
                if *c > Int::ZERO {
                    pair.0 += 1;
                } else {
                    pair.1 += 1;
                }
            }
        }
        let best = counts
            .into_iter()
            .min_by_key(|(m, (a, b))| (a * (b - 1), *m))
            .unwrap()
            .0
            .clone();
        let (mut above, mut below) = (Vec::new(), Vec::new());
        for (terms, at) in lines {
            let p = Poly::new(terms, at);
            if let Some(i) = p.position(&best) {
                if p.terms[i].1 > Int::ZERO {
                    above.push((p, i));
                } else {
                    below.push((p, i));
                }
            } else {
                after.insert(p.terms.clone(), p.at.clone());
                if after.len() > LIMIT {
                    limits.hit("solver row");
                    return false;
                }
            }
        }
        for (low, i) in &below {
            let under = low.without(*i);
            let b = -&low.terms[*i].1;
            let pairs = above.iter().map(|(high, j)| {
                let over = high.without(*j);
                let a = &high.terms[*j].1;
                over.scale(&b).add_scaled(&under, a)
            });
            // Include the implicit lower bound of zero. Stop as soon as
            // there are too many distinct rows, even within one pairing.
            for row in std::iter::once(under.clone()).chain(pairs) {
                if !keep(row, &mut after) {
                    return true;
                }
                if after.len() > LIMIT {
                    limits.hit("solver row");
                    return false;
                }
            }
        }
        steps.push((
            best,
            above.into_iter().chain(below).map(|(p, _)| p).collect(),
        ));
        lines = after;
    }
    if let Some(numbers) = example(steps) {
        if meets(&numbers, constraints) {
            examples.insert(0, numbers);
        }
    }
    false
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::poly::var;

    #[test]
    fn stop_during_pairing() {
        let [x, y, z] = [0, 1, 2].map(var);
        let mut rows = vec![];
        // Pairing the last row with the first would find a contradiction,
        // but only after producing more than LIMIT distinct rows.
        for i in 2..22 {
            rows.push(x.plus(&z).minus(&y.scale(&Int::Small(i))));
            rows.push(y.minus(&x.scale(&Int::Small(i))).minus(&z).offset(1));
        }
        rows.push(x.plus(&z).minus(&y.scale(&Int::Small(22))));
        rows.push(y.minus(&x.plus(&z).scale(&Int::Small(22))).offset(-1));
        let limits = Limits::default();
        let mut examples = vec![];
        let pair = [rows[0].clone(), rows.last().unwrap().clone()];
        assert!(contradicts(&pair, &mut examples, &limits));
        assert!(!contradicts(&rows, &mut examples, &limits));
        assert!(examples.is_empty());
        assert!(limits.0.borrow().contains("solver row"));
    }

    #[test]
    fn contradiction_and_witness() {
        let (x, y) = (var(0), var(1));
        let limits = Limits::default();
        let mut examples = Vec::new();
        let mut rows = vec![
            x.minus(&y).offset(-1),
            y.clone().offset(-2),
            x.neg().offset(3),
        ];
        assert!(!contradicts(&rows, &mut examples, &limits));
        assert!(meets(&examples[0], &rows));
        rows.push(y.neg().offset(1));
        assert!(contradicts(&rows, &mut examples, &limits));
    }

    // n + 63 = low + 2^22 * high + 64 * field, with low <= 63 and
    // n <= limit. A word of a counter below n is past the field only
    // where high can be more than 0.
    #[test]
    fn rounded_bounds() {
        let [word, field, high, low, n, j] = [0, 1, 2, 3, 4, 5].map(var);
        let sum = low
            .plus(&high.scale(&Int::pow2(22)))
            .plus(&field.scale(&Int::Small(64)));
        let rows = |limit: i128| {
            vec![
                word.minus(&field).offset(-1),
                field.neg().offset(65535),
                sum.minus(&n).offset(-63),
                n.minus(&sum).offset(63),
                j.minus(&word.scale(&Int::Small(64))).offset(-1),
                low.neg().offset(63),
                n.minus(&j),
                n.neg().offset(limit),
            ]
        };
        let limits = Limits::default();
        let mut examples = Vec::new();
        assert!(contradicts(&rows(1 << 20), &mut examples, &limits));
        assert!(!contradicts(&rows((1 << 22) + 64), &mut examples, &limits));
    }
}
