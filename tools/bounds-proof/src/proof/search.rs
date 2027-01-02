//! Bounded proof search. Start with facts about the goal, widen to
//! dependent values, then split on alternative paths through the IR.
use super::*;

struct Selection {
    rows: Rows,
    about: Atoms,
    used: Set<usize>,
    done: Atoms,
}

fn touches(ways: &Ways, about: &Atoms) -> bool {
    ways.iter()
        .flatten()
        .flat_map(Poly::atoms)
        .any(|a| about.contains(&a))
}

impl<'a> Proof<'a> {
    pub(super) fn holds(&mut self, goal: &Poly, block: &'a str, depth: usize) -> bool {
        if let Some(n) = goal.value() {
            return *n >= Int::ZERO;
        }
        if goal.nonnegative_coefficients() {
            return true;
        }
        if depth > DEPTH || self.late {
            return false;
        }
        let facts = self.facts(block, depth);
        self.impossible(&[vec![vec![goal.neg().offset(-1)]]], &facts, block, depth)
    }

    pub(super) fn impossible(
        &mut self,
        asked: &[Ways],
        facts: &Facts,
        block: &'a str,
        depth: usize,
    ) -> bool {
        let split = std::mem::take(&mut self.split);
        let ways = asked
            .iter()
            .fold(vec![vec![]], |w, a| facts::cross(self.limits, &w, a));
        let result = ways.iter().all(|g| self.one(g, facts, block, depth));
        self.split = split;
        result
    }

    pub(super) fn one(
        &mut self,
        asked: &[Poly],
        facts: &Facts,
        block: &'a str,
        depth: usize,
    ) -> bool {
        if self.late {
            return false;
        }
        let mut certain = vec![];
        let mut open = vec![];
        for ways in facts {
            match ways.as_slice() {
                [] => return true,
                [group] => certain.push(group),
                _ => open.push(ways.as_ref()),
            }
        }
        let mut selected = Selection {
            rows: asked.to_vec(),
            about: asked.iter().flat_map(Poly::atoms).collect(),
            used: Set::default(),
            done: Atoms::new(),
        };
        let named: Vec<Atoms> = certain
            .iter()
            .map(|g| g.iter().flat_map(Poly::atoms).collect())
            .collect();
        self.gather(&certain, &named, false, &mut selected);
        let close = selected.about.clone();
        if self.check(asked, &open, &certain, &selected) {
            return true;
        }
        if depth < 2 {
            let before = selected.rows.len();
            self.gather(&certain, &named, true, &mut selected);
            if selected.rows.len() > before && self.check(asked, &open, &certain, &selected) {
                return true;
            }
        }
        if self.by_cases(asked, facts, &close, block, depth) {
            return true;
        }
        if depth != 0 {
            return false;
        }
        let beside: Atoms = open
            .iter()
            .filter(|w| touches(w, &close))
            .flat_map(|w| w.iter().flatten().flat_map(Poly::atoms))
            .filter(|a| !close.contains(a))
            .collect();
        !beside.is_empty() && self.by_cases(asked, facts, &beside, block, depth)
    }

    fn check(
        &mut self,
        asked: &[Poly],
        open: &[&Ways],
        certain: &[&Rows],
        selected: &Selection,
    ) -> bool {
        let mut chosen = selected.rows.clone();
        chosen.extend(self.products(&chosen));
        if self.contradicts(&chosen, false) {
            return true;
        }
        let about = &selected.about;
        let first = asked.iter().flat_map(Poly::atoms).collect();
        let mut near: Vec<_> = open.iter().copied().filter(|w| touches(w, about)).collect();
        near.sort_by_key(|w| (!touches(w, &first), w.len()));
        near.truncate(5);
        // A conditional bound may be the only alternative mentioning
        // the size. Look for the branch that establishes its guard too.
        if near.len() == 1 && open.len() > 1 {
            let guard = near[0]
                .iter()
                .flatten()
                .flat_map(Poly::atoms)
                .filter(|a| !about.contains(a))
                .collect();
            near.extend(
                open.iter()
                    .copied()
                    .filter(|w| !touches(w, about) && touches(w, &guard))
                    .take(4),
            );
        }
        // Try each disjunction separately before taking pairs. The order
        // matters because each solver query consumes part of the budget.
        let singles = near.iter().map(|&w| (w, None));
        let pairs = near
            .iter()
            .enumerate()
            .flat_map(|(i, &a)| near[i + 1..].iter().map(move |&b| (a, Some(b))));
        for (a, b) in singles.chain(pairs) {
            if a.len() * b.map_or(1, Vec::len) > CASES {
                continue;
            }
            let new: Atoms = a
                .iter()
                .chain(b.into_iter().flatten())
                .flatten()
                .flat_map(Poly::atoms)
                .filter(|a| !about.contains(a))
                .collect();
            let old = chosen.len();
            if !new.is_empty() {
                for g in certain {
                    // One bound, or the two that make an equality.
                    if g.len() <= 2 && g.iter().flat_map(Poly::atoms).all(|a| new.contains(&a)) {
                        chosen.extend_from_slice(g);
                    }
                }
            }
            let both;
            let ways = if let Some(b) = b {
                both = facts::cross(self.limits, a, b);
                &both
            } else {
                a
            };
            let impossible = ways.iter().all(|g| {
                let n = chosen.len();
                chosen.extend_from_slice(g);
                let answer = self.contradicts(&chosen, true);
                chosen.truncate(n);
                answer
            });
            if impossible {
                return true;
            }
            chosen.truncate(old);
        }
        false
    }

    fn gather(&mut self, certain: &[&Rows], named: &[Atoms], through: bool, s: &mut Selection) {
        let c = self.code;
        for _ in 0..ROUNDS {
            let before = s.rows.len();
            for &a in &s.about {
                if s.done.insert(a) && c.name(a).starts_with('%') {
                    s.rows.extend(self.beside(c.name(a)));
                }
            }
            for (i, has) in named.iter().enumerate() {
                if s.used.contains(&i) {
                    continue;
                }
                if !has.is_disjoint(&s.about)
                    || through
                        && has.iter().any(|&a| {
                            let r = c.name(a);
                            r.starts_with('%') && !self.around(r).is_disjoint(&s.about)
                        })
                {
                    s.used.insert(i);
                    s.rows.extend_from_slice(certain[i]);
                }
            }
            let n = s.about.len();
            s.about
                .extend(s.rows[before..].iter().flat_map(Poly::atoms));
            if n == s.about.len() {
                break;
            }
        }
    }

    // Lift linear inequalities to products already present, multiplying
    // only by nonnegative terms.
    pub(super) fn products(&self, chosen: &[Poly]) -> Rows {
        let pairs = |rows: &[Poly]| -> BTreeSet<Mono> {
            rows.iter()
                .flat_map(|p| p.terms.iter())
                .filter(|(m, _)| m.len() > 1)
                .map(|(m, _)| m.clone())
                .collect()
        };
        let mut pending = pairs(chosen);
        if pending.is_empty() {
            return vec![];
        }
        let lines: Vec<_> = chosen
            .iter()
            .filter(|p| {
                p.len() <= 6
                    && p.at > Int::Small(-1 << 31)
                    && p.at < Int::Small(1 << 31)
                    && p.terms.iter().all(|(m, _)| m.len() == 1)
            })
            .collect();
        let mut out = vec![];
        let mut done = Set::default();
        for _ in 0..2 {
            for m in pending
                .into_iter()
                .filter(|m| done.insert(m.clone()))
                .take(12)
            {
                for (i, &a) in m.iter().enumerate() {
                    let mut rest = m.clone();
                    rest.remove(i);
                    let factor = Poly::term(rest, Int::ONE);
                    for p in &lines {
                        if p.terms.iter().any(|(t, _)| t[0] == a) {
                            out.extend(p.times(&factor, self.limits));
                            if out.len() == solver::LIMIT / 2 {
                                return out;
                            }
                        }
                    }
                }
            }
            pending = pairs(&out);
        }
        out
    }
}
