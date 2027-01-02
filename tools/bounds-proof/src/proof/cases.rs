//! Split a goal on incoming paths or selected values.
use super::*;

// The most proofs by the ways into a block that may fail for one block.
const MISSES: usize = 4;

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
            if join
                .incoming
                .iter()
                .all(|&before| self.came(before, home, &together, asked, facts, block, depth))
            {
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
                "umin" | "umax" | "smin" | "smax" => {
                    let (x, y) = (
                        self.value(p[0], ins.bits, depth),
                        self.value(p[1], ins.bits, depth),
                    );
                    // The signed ones are the unsigned ones of numbers
                    // that are not negative as signed.
                    if ins.op.starts_with('s') {
                        let half = Poly::constant(Int::pow2(ins.bits - 1)).offset(-1);
                        let home = c.home[r];
                        if !(self.bounded(&half.minus(&x), home)
                            && self.bounded(&half.minus(&y), home))
                        {
                            continue;
                        }
                    }
                    let less = if ins.op.ends_with("min") {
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
        // Asked again about what the open facts hold, the ways were tried.
        let named: Atoms = asked.iter().flat_map(Poly::atoms).collect();
        if !(depth == 0 || self.ways) || named.iter().all(|a| !about.contains(a)) {
            return false;
        }
        // A failed attempt takes no work from what is tried after it.
        let work = self.work;
        // Nor is it made again and again for a block where it fails:
        // most of what is asked there is asked of the same ways.
        let inner = self.ways;
        if !inner && self.missed.get(block).is_some_and(|n| *n >= MISSES) {
            return false;
        }
        let answer = self.by_ways(asked, facts, about, block, depth);
        if !answer {
            self.work = work;
            if !inner {
                *self.missed.entry(block).or_default() += 1;
            }
        }
        answer
    }

    // The proof with a block come to from one of the blocks before it.
    #[allow(clippy::too_many_arguments)]
    fn came(
        &mut self,
        before: &'a str,
        home: &'a str,
        together: &[&'a str],
        asked: &[Poly],
        facts: &Facts,
        block: &'a str,
        depth: usize,
    ) -> bool {
        let c = self.code;
        let given: Vec<_> = together
            .iter()
            .map(|r| c.defs[r].incoming_value(before))
            .collect();
        let mut more = Rc::unwrap_or_clone(self.facts(before, depth + 1));
        more.push(Rc::new(self.edge(before, home, depth + 1)));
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
        let answer = self.put(together, &given, asked, &all, block, depth);
        self.split.remove(home);
        answer
    }

    // Split on the ways into a block that every way to this one goes
    // through, where no register says which way it was but one of the
    // ways holds something about what is asked. As for a phi, the block
    // is no loop head, so what held on the way into it holds here: a
    // register of a fact there is set again only on a way that comes
    // into the block again.
    fn by_ways(
        &mut self,
        asked: &[Poly],
        facts: &Facts,
        about: &Atoms,
        block: &'a str,
        depth: usize,
    ) -> bool {
        let c = self.code;
        let (mut name, mut tried) = (block, 0);
        // One block for a way of another, to keep the search small.
        let most = if self.ways { 1 } else { 2 };
        while name != c.order[0] && tried < most {
            if let Some(&before) = self.split.get(name) {
                // What holds on that way is among the facts.
                name = before;
                continue;
            }
            let join = &c.blocks[name];
            let into: Vec<&'a str> = join
                .incoming
                .iter()
                .copied()
                .filter(|b| c.above.contains_key(b))
                .collect();
            if (2..=JOINS).contains(&into.len()) && !c.loops.contains_key(name) {
                let mut told = false;
                for &before in &into {
                    let more = self.facts(before, depth + 1);
                    let edge = Rc::new(self.edge(before, name, depth + 1));
                    told = more.iter().chain([&edge]).any(|w| {
                        !facts.contains(w)
                            && w.iter()
                                .flatten()
                                .flat_map(Poly::atoms)
                                .any(|a| about.contains(&a))
                    });
                    if told {
                        break;
                    }
                }
                if told {
                    tried += 1;
                    let together: Vec<_> = join
                        .defs
                        .iter()
                        .copied()
                        .filter(|r| c.defs[r].op == "phi")
                        .collect();
                    let within = std::mem::replace(&mut self.ways, true);
                    let answer = into
                        .iter()
                        .all(|&b| self.came(b, name, &together, asked, facts, block, depth));
                    self.ways = within;
                    if answer {
                        return true;
                    }
                }
            }
            name = c.above[name];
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
                let ways = Rc::make_mut(ways);
                for g in ways.iter_mut() {
                    for p in g {
                        let Some(replaced) = p.replace(&values, self.limits) else {
                            return false;
                        };
                        *p = replaced;
                        if p.value().is_some_and(|n| *n < Int::ZERO) {
                            break;
                        }
                    }
                }
                ways.retain(|g| !g.iter().any(|p| p.value().is_some_and(|n| *n < Int::ZERO)));
            }
        }
        changed.push(Rc::new(vec![also]));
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
            changed.push(Rc::new(vec![
                vec![plain.neg(), plain],
                vec![wrapped.neg(), wrapped],
            ]));
        }
        let again = given.iter().any(|g| {
            c.defs.get(g).is_some_and(|op| op.text.starts_with("phi "))
                && !c.loops.contains_key(c.home[g])
        });
        let Some(replaced): Option<Rows> = asked
            .iter()
            .map(|p| p.replace(&values, self.limits))
            .collect()
        else {
            return false;
        };
        self.one(&replaced, &changed, block, depth + usize::from(!again))
    }

    // A subtraction may be exact at the check even when it could wrap
    // at its definition. Clang can also encode a subtraction as an add.
    pub(super) fn differences(&mut self, asked: &[Rows], facts: &Facts, joined: &[&str]) -> Facts {
        let c = self.code;
        let certain: Vec<_> = facts
            .iter()
            .filter(|w| w.len() == 1)
            .flat_map(|w| &w[0])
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
                result.push(Rc::new(vec![vec![diff.clone(), diff.neg()]]));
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
                    if a != b && offset.nonnegative_coefficients() {
                        result.push(Rc::new(vec![vec![offset.plus(&var(*b)).minus(&var(*a))]]));
                    }
                }
            }
        }
        result
    }
}
