//! Keep a field across a call that cannot change it. The field has to
//! have been read or set on every way to the call, through an address that
//! is still there, and nothing that the call can reach may write that
//! member of that struct type. See effects.rs for what a call can write.
use super::*;

// A load or a store of a member, or a note's own read of one.
pub(super) struct Access {
    line: usize,
    // a note at a call is read before the call
    before: bool,
    address: String,
    structure: String,
    index: usize,
    // the pointers in other structs that the address was come to through
    links: Vec<String>,
}

#[derive(Default)]
pub(super) struct Across {
    // The block that each line is in, and for each block where it
    // starts and ends in a walk of the tree of dominators.
    blocks: Vec<usize>,
    spans: Vec<(usize, usize)>,
    accesses: Vec<Access>,
    places: IndexMap<String, Vec<usize>>,
    // What a note came to through the fields that it names (through() in
    // notes.rs): the name of the struct, the pointers on the way to it,
    // and whether it is within a local variable.
    made: Map<String, (String, Vec<String>, bool)>,
}

pub(in crate::instrument) fn successors(lines: &[&str]) -> (Vec<usize>, Vec<Vec<usize>>) {
    let mut blocks = Vec::with_capacity(lines.len());
    let mut names: Map<&str, usize> = Map::default();
    let mut count = 1;
    for line in lines {
        if let Some(name) = label(line) {
            names.insert(name.trim_matches('"'), count);
            count += 1;
        }
        blocks.push(count - 1);
    }
    let mut next = vec![vec![]; count];
    for (line, &block) in lines.iter().zip(&blocks) {
        if !line.contains("label %") {
            continue;
        }
        for c in rx!(r#"label %("[^"]*"|[-\w.$]+)"#).captures_iter(line) {
            if let Some(&to) = names.get(c[1].trim_matches('"')) {
                if !next[block].contains(&to) {
                    next[block].push(to);
                }
            }
        }
    }
    (blocks, next)
}

// Where each block starts and ends in a walk of the dominator tree. A
// block that nothing leads to is only within itself.
fn dominators(next: &[Vec<usize>]) -> Vec<(usize, usize)> {
    let n = next.len();
    let mut order = vec![];
    let mut state = vec![0u8; n];
    let mut stack = vec![(0, 0)];
    state[0] = 1;
    while let Some(&mut (block, ref mut at)) = stack.last_mut() {
        if let Some(&to) = next[block].get(*at) {
            *at += 1;
            if state[to] == 0 {
                state[to] = 1;
                stack.push((to, 0));
            }
        } else {
            order.push(block);
            stack.pop();
        }
    }
    order.reverse();
    let mut number = vec![usize::MAX; n];
    for (i, &block) in order.iter().enumerate() {
        number[block] = i;
    }
    let mut before = vec![vec![]; n];
    for (from, list) in next.iter().enumerate() {
        if number[from] != usize::MAX {
            for &to in list {
                before[to].push(from);
            }
        }
    }
    let mut idom = vec![usize::MAX; n];
    idom[0] = 0;
    let mut changed = true;
    while changed {
        changed = false;
        for &block in order.iter().skip(1) {
            let mut best = usize::MAX;
            for &p in &before[block] {
                if idom[p] == usize::MAX {
                    continue;
                }
                if best == usize::MAX {
                    best = p;
                    continue;
                }
                let (mut a, mut b) = (p, best);
                while a != b {
                    while number[a] > number[b] {
                        a = idom[a];
                    }
                    while number[b] > number[a] {
                        b = idom[b];
                    }
                }
                best = a;
            }
            if idom[block] != best {
                idom[block] = best;
                changed = true;
            }
        }
    }
    let mut children = vec![vec![]; n];
    for &block in order.iter().skip(1) {
        children[idom[block]].push(block);
    }
    let mut spans = vec![(usize::MAX, 0); n];
    let mut clock = 0;
    let mut stack = vec![(0, 0)];
    spans[0].0 = 0;
    while let Some(&mut (block, ref mut at)) = stack.last_mut() {
        if let Some(&child) = children[block].get(*at) {
            *at += 1;
            clock += 1;
            spans[child].0 = clock;
            stack.push((child, 0));
        } else {
            spans[block].1 = clock;
            stack.pop();
        }
    }
    spans
}

impl<'a> Body<'a> {
    // One name for a struct however the code comes to it: through a
    // parameter or a local pointer, a pointer in another struct, or a
    // struct that is part of another.
    fn place(&self, register: &str, depth: u8, links: &mut Vec<String>) -> String {
        if let Some((place, through, _)) = self.across.made.get(register) {
            links.extend(through.iter().cloned());
            return place.clone();
        }
        let r = self.same(register);
        if depth > 8 {
            return r;
        }
        match self.def(&r) {
            ("call", rest) if rest.contains("@llvm.ptr.annotation") => {
                match rx!(r"\(ptr (%[-\w.]+)").captures(rest) {
                    Some(c) => self.place(&c[1], depth + 1, links),
                    None => r,
                }
            }
            ("getelementptr", _) => match self.field_of(&r) {
                Some((base, structure, i)) => {
                    format!("{}.{structure}#{i}", self.place(&base, depth + 1, links))
                }
                None => r,
            },
            ("load", rest) => {
                let Some(c) = rx!(r"^ptr, ptr (%[-\w.]+)").captures(rest) else {
                    return r;
                };
                let address = &c[1];
                if self.kept(address) {
                    // a local pointer that is set in more than one place
                    format!("{address}~")
                } else if let Some((base, structure, i)) = self.field_of(address) {
                    let from = self.place(&base, depth + 1, links);
                    links.push(format!("{from}|{structure}#{i}"));
                    format!("{from}>{structure}#{i}")
                } else {
                    r
                }
            }
            _ => r,
        }
    }

    // Whether an address is within a local variable, which clang follows
    // by itself, and which may be gone by the time of a later call.
    pub(super) fn own(&self, address: &str) -> bool {
        if let Some(&(_, _, own)) = self.across.made.get(address) {
            return own;
        }
        let mut r = address.to_owned();
        for _ in 0..40 {
            let (op, rest) = self.def(&r);
            let through = match op {
                "alloca" => return true,
                "getelementptr" => true,
                "call" => rest.contains("@llvm.ptr.annotation"),
                _ => false,
            };
            match rx!(r"ptr (%[-\w.]+)").captures(rest).filter(|_| through) {
                Some(c) => r = c[1].to_owned(),
                None => return false,
            }
        }
        false
    }

    fn scalar(&self, structure: &str, index: usize) -> Option<&'a str> {
        let kind = self.member(structure, index).ok()?;
        let fits = kind == "ptr"
            || kind
                .strip_prefix('i')
                .and_then(|n| n.parse::<u32>().ok())
                .is_some_and(|n| n <= 64);
        fits.then_some(kind)
    }

    fn record(&mut self, mut access: Access, base: &str) {
        let place = self.place(base, 0, &mut access.links);
        let key = format!("{place}|{}#{}", access.structure, access.index);
        let n = self.across.accesses.len();
        self.across.accesses.push(access);
        self.across.places.entry(key).or_default().push(n);
    }

    pub(super) fn find_accesses(&mut self) {
        let (blocks, next) = successors(self.lines);
        self.across.spans = dominators(&next);
        self.across.blocks = blocks;
        for (line, &text) in self.lines.iter().enumerate() {
            let Some((_, op, rest)) = parts(text) else {
                continue;
            };
            let address = match op {
                "load" => rx!(r"^(?:volatile |atomic )*\S+, ptr (%[-\w.]+)(?:,|$)").captures(rest),
                "store" => {
                    rx!(r"^(?:volatile |atomic )*\S+ [^,]+, ptr (%[-\w.]+)(?:,|$)").captures(rest)
                }
                _ => None,
            };
            let Some(address) = address.map(|c| c.get(1).unwrap().as_str()) else {
                continue;
            };
            let Some((base, structure, index)) = self.field_of(address) else {
                continue;
            };
            if self.scalar(&structure, index).is_none() || self.own(address) {
                continue;
            }
            self.record(
                Access {
                    line,
                    before: false,
                    address: address.to_owned(),
                    structure,
                    index,
                    links: vec![],
                },
                &base,
            );
        }
    }

    // The struct that a note comes to from 'base' through field 'index',
    // which is a struct itself or, with 'pointer', a pointer to one.
    pub(super) fn step(
        &mut self,
        base: &str,
        structure: &str,
        index: usize,
        pointer: bool,
        to: &str,
    ) {
        let mut links = vec![];
        let from = self.place(base, 0, &mut links);
        let place = if pointer {
            links.push(format!("{from}|{structure}#{index}"));
            format!("{from}>{structure}#{index}")
        } else {
            format!("{from}.{structure}#{index}")
        };
        let own = !pointer && self.own(base);
        self.across.made.insert(to.to_owned(), (place, links, own));
    }

    // A note's own read of a field, which it takes to be there.
    pub(super) fn noted(&mut self, base: &str, structure: &str, index: usize, address: &str) {
        if self.across.blocks.is_empty()
            || self.scalar(structure, index).is_none()
            || self.own(base)
        {
            return;
        }
        self.record(
            Access {
                line: self.index,
                before: true,
                address: address.to_owned(),
                structure: structure.to_owned(),
                index,
                links: vec![],
            },
            base,
        );
    }

    fn reaches(&self, access: &Access) -> bool {
        let across = &self.across;
        let (from, to) = (across.blocks[access.line], across.blocks[self.index]);
        if from == to {
            return access.line < self.index || access.before && access.line == self.index;
        }
        let (a, b) = (across.spans[from], across.spans[to]);
        a.0 != usize::MAX && a.0 <= b.0 && b.0 <= a.1
    }

    // Say of each field that was read or set on the way here, and that the
    // call cannot change, that it is the same once the call has returned.
    // Structs that the function has a pointer to of its own are left to
    // the rule that is older than this one (unchanged() in calls.rs).
    pub(super) fn across(&mut self, name: &str) -> Result<Vec<String>> {
        if name == "free" || name.starts_with("rws.") || self.across.places.is_empty() {
            return Ok(vec![]);
        }
        let lib = self.lib;
        let Some(call) = lib.effects(&self.module.key(self.name), self.index) else {
            return Ok(vec![]);
        };
        // The second time round, the pointers of the function's own structs
        // that lead to what the first has kept: the field is the same one
        // after the call only if the way to it is.
        let mut kept = vec![];
        let mut links: Set<&str> = Set::default();
        for near in [false, true] {
            for (key, list) in &self.across.places {
                let place = key.split('|').next().unwrap();
                let here = self.here.iter().any(|(base, _)| base == place);
                if here != near || near && !links.contains(key.as_str()) {
                    continue;
                }
                let found = list
                    .iter()
                    .map(|&n| &self.across.accesses[n])
                    .filter(|a| self.reaches(a))
                    .max_by_key(|a| a.line);
                let Some(access) = found else {
                    continue;
                };
                if !call.leaves(&access.structure, access.index) {
                    continue;
                }
                let Some(kind) = self.scalar(&access.structure, access.index) else {
                    continue;
                };
                links.extend(access.links.iter().map(String::as_str));
                kept.push((kind, access.address.clone()));
            }
        }
        let mut after = vec![];
        for (kind, address) in kept {
            let before = self.emit(format!("load {kind}, ptr {address}"));
            self.count += 2;
            let (now, same) = (
                format!("%rws.v.{}", self.count - 1),
                format!("%rws.v.{}", self.count),
            );
            after.push(format!("  {now} = load {kind}, ptr {address}"));
            after.push(format!("  {same} = icmp eq {kind} {now}, {before}"));
            after.push(format!("  call void @llvm.assume(i1 {same})"));
        }
        Ok(after)
    }
}
