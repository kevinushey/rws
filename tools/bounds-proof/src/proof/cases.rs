//! Split a goal on incoming paths or selected values.
use super::*;
impl<'a> Proof<'a> {
    pub(super) fn by_cases(
        &mut self,
        asked: &[Poly],
        facts: &Facts,
        about: &Atoms,
        block: &'a str,
        depth: usize,
    ) -> bool {
        if depth >= DEPTH || self.late {
            return false;
        }
        let c = self.code;
        let mut tried = Set::default();
        for &a in about {
            let r = c.name(a);
            if c.defs.get(r).is_none_or(|op| op.op != "phi") {
                continue;
            }
            let home = c.home[r];
            let join = &c.blocks[home];
            if tried.contains(home)
                || self.split.contains_key(home)
                || c.loops.contains_key(home)
                // A recognizer can return zero from many separate tests.
                || join.incoming.len() > 12
            {
                continue;
            }
            if !c.leads(home, block) && !self.split.values().any(|b| c.leads(home, b)) {
                continue;
            }
            tried.insert(home);
            if tried.len() > 2 {
                break;
            }
            // Phi nodes in the same block must all choose the same predecessor.
            let together: Vec<_> = join
                .defs
                .iter()
                .copied()
                .filter(|r| c.defs[r].op == "phi")
                .collect();
            if join.incoming.iter().all(|&before| {
                let given: Vec<_> = together
                    .iter()
                    .map(|r| c.defs[r].incoming_value(before))
                    .collect();
                let mut more = self.facts(before, depth + 1);
                more.push(self.edge(before, home, depth + 1));
                // The size and capacity after a reserve can both be
                // phis. Use the postcondition on their incoming edge.
                if given.len() > 1 {
                    more.extend(self.differences(&[], &more, &given));
                }
                let mut all = facts.clone();
                all.extend(
                    more.into_iter()
                        .filter(|w| w.len() != 1 || !w[0].is_empty()),
                );
                self.split.insert(home, before);
                let answer = self.put(&together, &given, asked, &all, block, depth);
                self.split.remove(home);
                answer
            }) {
                return true;
            }
        }
        for &a in about {
            let r = c.name(a);
            let Some(ins) = c.defs.get(r) else { continue };
            if tried.len() >= 3 || tried.contains(r) || self.split.contains_key(r) {
                continue;
            }
            let p = &ins.args;
            let choices = match ins.op {
                "select" => [
                    (p[1], self.condition(p[0], true, depth)),
                    (p[2], self.condition(p[0], false, depth)),
                ],
                "umin" | "umax" => {
                    let (x, y) = (
                        self.value(p[0], ins.bits, depth),
                        self.value(p[1], ins.bits, depth),
                    );
                    let less = if ins.op == "umin" {
                        y.minus(&x)
                    } else {
                        x.minus(&y)
                    };
                    let other = less.neg();
                    [(p[0], vec![vec![less]]), (p[1], vec![vec![other]])]
                }
                _ => continue,
            };
            tried.insert(r);
            self.split.insert(r, block);
            let answer = choices.into_iter().all(|(v, ways)| {
                ways.into_iter().all(|way| {
                    let mut also = asked.to_vec();
                    also.extend(way);
                    self.put(&[r], &[v], &also, facts, block, depth)
                })
            });
            self.split.remove(r);
            if answer {
                return true;
            }
        }
        false
    }

    fn put(
        &mut self,
        registers: &[&'a str],
        given: &[&'a str],
        asked: &[Poly],
        facts: &Facts,
        block: &'a str,
        depth: usize,
    ) -> bool {
        let c = self.code;
        let mut values = Values::default();
        let mut also = vec![];
        for (&r, &v) in registers.iter().zip(given) {
            let value = self.value(v, c.defs[r].bits, depth);
            let a = c.atom(r);
            let diff = var(a).minus(&value);
            also.extend([diff.clone(), diff.neg()]);
            values.insert(a, value);
        }
        let mut changed = facts.clone();
        for ways in &mut changed {
            if ways
                .iter()
                .flatten()
                .flat_map(Poly::atoms)
                .any(|a| values.contains_key(&a))
            {
                ways.retain_mut(|g| {
                    for p in g {
                        *p = p.replace(&values);
                        if p.value().is_some_and(|n| *n < Int::ZERO) {
                            return false;
                        }
                    }
                    true
                });
            }
        }
        changed.push(vec![also]);
        // A selected value may wrap at its definition but be exact on
        // this arm. Consider both possible results until the guard
        // rules out wraparound. Limit the extra split to selects so it
        // does not crowd out facts about unrelated phi nodes.
        for (&r, &v) in registers.iter().zip(given) {
            if c.defs[r].op != "select" {
                continue;
            }
            let Some(ins) = c.defs.get(v) else { continue };
            if !matches!(ins.op, "add" | "sub") || values[&c.atom(r)] != var(c.atom(v)) {
                continue;
            }
            let a = self.value(ins.args[0], ins.bits, depth);
            let b = self.value(ins.args[1], ins.bits, depth);
            let modulus = Poly::constant(Int::pow2(ins.bits));
            let delta = var(c.atom(v)).minus(&a);
            let (plain, wrapped) = if ins.op == "add" {
                let plain = delta.minus(&b);
                let wrapped = plain.plus(&modulus);
                (plain, wrapped)
            } else {
                let plain = delta.plus(&b);
                let wrapped = plain.minus(&modulus);
                (plain, wrapped)
            };
            changed.push(vec![vec![plain.neg(), plain], vec![wrapped.neg(), wrapped]]);
        }
        let again = given.iter().any(|g| {
            c.defs.get(g).is_some_and(|op| op.text.starts_with("phi "))
                && !c.loops.contains_key(c.home[g])
        });
        let replaced: Rows = asked.iter().map(|p| p.replace(&values)).collect();
        self.one(&replaced, &changed, block, depth + usize::from(!again))
    }

    // A subtraction may be exact at the check even when it could wrap
    // at its definition. Clang can also encode a subtraction as an add.
    pub(super) fn differences(&mut self, asked: &[Rows], facts: &Facts, joined: &[&str]) -> Facts {
        let c = self.code;
        let certain: Vec<_> = facts
            .iter()
            .filter(|w| w.len() == 1)
            .flatten()
            .flatten()
            .collect();
        let names: Atoms = asked
            .iter()
            .flatten()
            .chain(certain.iter().copied())
            .flat_map(Poly::atoms)
            .collect();
        let mut result = vec![];
        let mut distances: Map<_, Vec<_>> = Map::default();
        let targets: Atoms = asked.iter().flatten().flat_map(Poly::atoms).collect();
        for a in names {
            let Some(ins) = c.defs.get(c.name(a)) else {
                continue;
            };
            if !matches!(ins.op, "sub" | "add")
                || ins.bits != 64
                || !matches!(ins.flags, "" | "nsw ")
            {
                continue;
            }
            if !joined.is_empty() && !ins.args.iter().all(|r| joined.contains(r)) {
                continue;
            }
            let p = self.value(ins.args[0], 64, 0);
            let q = self.value(ins.args[1], 64, 0);
            let exact = if ins.op == "sub" {
                distances
                    .entry(ins.args[0])
                    .or_default()
                    .push((a, q.clone()));
                p.minus(&q)
            } else {
                p.plus(&q).offset(-1 << 64)
            };
            let about: Atoms = p.atoms().chain(q.atoms()).collect();
            let mut near: Rows = certain
                .iter()
                .copied()
                .filter(|p| p.atoms().any(|a| about.contains(&a)))
                .cloned()
                .collect();
            near.push(exact.neg().offset(-1));
            if self.answer(&near, false) {
                let diff = var(a).minus(&exact);
                result.push(vec![vec![diff.clone(), diff.neg()]]);
            }
        }
        // For unsigned byte distances to the same end, the total
        // is the distance from the advanced pointer plus its offset,
        // modulo 2^64. Wrapping can only reduce a nonnegative sum.
        for group in distances.values() {
            for (a, base) in group {
                if !targets.contains(a) {
                    continue;
                }
                for (b, start) in group {
                    let offset = start.minus(base);
                    if a != b
                        && offset.at >= Int::ZERO
                        && offset.terms.iter().all(|(_, k)| *k >= Int::ZERO)
                    {
                        result.push(vec![vec![offset.plus(&var(*b)).minus(&var(*a))]]);
                    }
                }
            }
        }
        result
    }
}
