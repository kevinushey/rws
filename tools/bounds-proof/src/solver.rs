//! Eliminate equalities first, then pair lower and upper bounds. Treat
//! different monomials as independent nonnegative integers. This relaxation
//! may miss a proof but cannot establish a contradiction by itself.
use crate::integer::Int;
use crate::poly::{num, Mono, Poly, Terms};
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

pub fn contradicts(constraints: &[Poly], examples: &mut Vec<Example>) -> bool {
    let mut lines = Lines::default();
    let mut steps = Vec::new();
    for p in constraints {
        if !keep(p.clone(), &mut lines) {
            return true;
        }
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
            }
        }
        for (low, i) in &below {
            let under = low.without(*i);
            let b = -&low.terms[*i].1;
            if !keep(under.clone(), &mut after) {
                return true;
            }
            for (high, j) in &above {
                let over = high.without(*j);
                let a = &high.terms[*j].1;
                if !keep(over.scale(&b).add_scaled(&under, a), &mut after) {
                    return true;
                }
            }
        }
        if after.len() > LIMIT {
            return false;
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
    fn contradiction_and_witness() {
        let (x, y) = (var(0), var(1));
        let mut examples = Vec::new();
        let mut rows = vec![
            x.minus(&y).offset(-1),
            y.clone().offset(-2),
            x.neg().offset(3),
        ];
        assert!(!contradicts(&rows, &mut examples));
        assert!(meets(&examples[0], &rows));
        rows.push(y.neg().offset(1));
        assert!(contradicts(&rows, &mut examples));
    }
}
