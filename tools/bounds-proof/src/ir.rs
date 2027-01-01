//! The subset of optimized LLVM IR used by the prover. Unknown values
//! stay symbolic. Unknown control flow is an error: missing an edge could
//! make a reachable failure appear unreachable.
use crate::integer::Int;
use crate::poly::Atom;
use indexmap::IndexMap;
use rustc_hash::{FxHashMap as Map, FxHashSet as Set};
use std::collections::BTreeSet;

macro_rules! rx {
    ($pattern:literal) => {{
        static RE: std::sync::LazyLock<regex::Regex> =
            std::sync::LazyLock::new(|| regex::Regex::new($pattern).unwrap());
        &*RE
    }};
}

pub fn clean(text: &str) -> std::borrow::Cow<'_, str> {
    rx!(r",? ![\w.]+ !\d+").replace_all(text, "")
}

pub fn entry_label(text: &str) -> String {
    let head = text.lines().next().expect("missing function");
    let start = rx!(r#"@(?:"[^"]*"|[-\w.$]+)\("#)
        .find(head)
        .expect("missing function name")
        .end();
    let end = closing(head, start - 1).expect("unbalanced LLVM parameters");
    head[start..end]
        .split(',')
        .filter(|s| rx!(r"%\d+$").is_match(s))
        .count()
        .to_string()
}

pub(crate) fn closing(text: &str, open: usize) -> Option<usize> {
    let start = open + 1;
    let params = &text[start..];
    let (mut depth, mut quoted) = (1, false);
    for (i, c) in params.char_indices() {
        match c {
            '"' => quoted = !quoted,
            '(' if !quoted => depth += 1,
            ')' if !quoted => {
                depth -= 1;
                if depth == 0 {
                    return Some(start + i);
                }
            }
            _ => {}
        }
    }
    None
}

fn bits(s: &str) -> u32 {
    s.strip_prefix('i')
        .and_then(|v| v.parse().ok())
        .unwrap_or(64)
}

fn size_of(kind: &str) -> Option<u64> {
    match kind {
        "double" | "ptr" => Some(8),
        "float" => Some(4),
        _ if kind.starts_with('i') => Some(1.max(kind[1..].parse::<u64>().ok()? / 8)),
        _ if kind.starts_with(['[', '<']) && kind.ends_with([']', '>']) => {
            let (n, element) = kind[1..kind.len() - 1].split_once(" x ")?;
            n.parse::<u64>().ok()?.checked_mul(size_of(element)?)
        }
        _ => None,
    }
}

// LLVM arguments can contain attributes such as range(i64 0, 100).
// As in borrows.split_arguments, split only at top-level commas.
pub(crate) fn split_arguments(parts: &str) -> impl Iterator<Item = &str> {
    let mut depth = 0;
    let mut quoted = false;
    parts
        .split(move |c| {
            match c {
                '"' => quoted = !quoted,
                _ if quoted => (),
                '(' | '[' | '{' | '<' => depth += 1,
                ')' | ']' | '}' | '>' => depth -= 1,
                ',' if depth == 0 => return true,
                _ => (),
            }
            false
        })
        .map(str::trim)
        .filter(|s| !s.is_empty())
}

#[derive(Debug)]
pub struct Op<'a> {
    pub text: &'a str,
    pub op: &'a str,
    pub flags: &'a str,
    pub bits: u32,
    pub dest: u32,
    pub size: u64,
    pub args: Vec<&'a str>,
    pub range: Option<(i128, i128)>,
}

impl<'a> Op<'a> {
    pub fn read(text: &'a str) -> Self {
        let binary = rx!(
            r"^(add|sub|mul|shl|lshr|ashr|udiv|sdiv|urem|srem|and|or|xor) ((?:nuw |nsw |exact |disjoint )*)(i\d+) (\S+), (\S+)$"
        );
        let cast =
            rx!(r"^(zext|sext|trunc|freeze) ((?:nneg |nuw |nsw )*)(i\d+) (\S+)(?: to (i\d+))?$");
        let element = rx!(
            r"^getelementptr ((?:inbounds |nuw |nusw )*)([^,\[{%]+|\[.*?\]+), ptr (\S+), (i\d+) (\S+)$"
        );
        let select = rx!(r"^select i1 (\S+), (i\d+|ptr) (\S+), (?:i\d+|ptr) (\S+)$");
        let phi = rx!(r"^phi (i\d+|ptr) (.*)$");
        let intrinsic = rx!(
            r"^(?:tail |musttail |notail )?call .*?(i\d+) @llvm\.(umin|umax|smin|smax|abs|usub\.sat|uadd\.sat)\.i\d+\((.*)\)"
        );
        let comparison = rx!(r"^icmp (samesign )?(\w+) (\S+) (\S+), (\S+)$");
        let pointer = rx!(r"^ptrtoint ptr (\S+) to i64$");
        let other = rx!(r"\bto (i\d+)$|^load (?:volatile |atomic )*(i\d+)|call .*?\b(i\d+) [@%]");
        let mut node = Self {
            text,
            op: "other",
            flags: "",
            bits: 64,
            dest: 64,
            size: 0,
            args: Vec::new(),
            range: None,
        };
        if let Some(c) = binary.captures(text) {
            let (_, [op, flags, ty, x, y]) = c.extract();
            node.op = op;
            node.flags = flags;
            node.bits = bits(ty);
            node.args = vec![x, y];
        } else if let Some(c) = cast.captures(text) {
            node.op = c.get(1).unwrap().as_str();
            node.flags = c.get(2).unwrap().as_str();
            node.bits = bits(&c[3]);
            node.args = vec![c.get(4).unwrap().as_str()];
            if let Some(to) = c.get(5) {
                node.dest = bits(to.as_str());
            }
        } else if let Some(c) = element.captures(text) {
            let (_, [flags, ty, base, index, by]) = c.extract();
            if let Some(size) = size_of(ty).filter(|s| *s > 0) {
                node.op = "element";
                node.flags = flags;
                node.size = size;
                node.dest = bits(index);
                node.args = vec![base, by];
            }
        } else if let Some(c) = select.captures(text) {
            let (_, [cond, ty, x, y]) = c.extract();
            node.op = "select";
            node.bits = bits(ty);
            node.args = vec![cond, x, y];
        } else if let Some(c) = phi.captures(text) {
            let (_, [ty, edges]) = c.extract();
            node.op = "phi";
            node.bits = bits(ty);
            for edge in rx!(r#"\[ (.+?), %("[^"]*"|\S+) \]"#).captures_iter(edges) {
                node.args.extend(edge.extract::<2>().1);
            }
            assert!(!node.args.is_empty(), "cannot read {text}");
        } else if let Some(c) = intrinsic.captures(text) {
            let (_, [ty, op, parts]) = c.extract();
            node.op = op;
            node.bits = bits(ty);
            node.args = split_arguments(parts)
                .map(|part| part.rsplit(' ').next().unwrap())
                .collect();
        } else if let Some(c) = comparison.captures(text) {
            node.op = "icmp";
            node.flags = c.get(1).map_or("", |s| s.as_str());
            node.bits = bits(&c[3]);
            node.args = [2, 4, 5].map(|i| c.get(i).unwrap().as_str()).to_vec();
        } else if let Some(c) = pointer.captures(text) {
            node.op = "freeze";
            node.args = vec![c.get(1).unwrap().as_str()];
        } else if let Some(c) = other.captures(text) {
            node.bits = bits(c.iter().skip(1).flatten().next().unwrap().as_str());
        }
        // Only a range before the callee describes the result. Arguments
        // can have their own ranges, even on a call returning i1.
        let result =
            rx!(r"^(?:tail |musttail |notail )?call (?:\w+ )*range\(i\d+ (-?\d+), (-?\d+)\)");
        if let Some(c) = result.captures(text) {
            if let (Ok(l), Ok(h)) = (c[1].parse(), c[2].parse()) {
                if 0 <= l && l < h {
                    node.range = Some((l, h));
                }
            }
        }
        node
    }

    pub fn incoming(&self) -> impl Iterator<Item = (&'a str, &'a str)> + '_ {
        self.args.chunks_exact(2).map(|e| (e[0], e[1]))
    }

    pub fn incoming_value(&self, name: &str) -> &'a str {
        self.incoming()
            .find(|(_, b)| *b == name)
            .expect("missing phi edge")
            .0
    }
}

#[derive(Default, Debug)]
pub enum End<'a> {
    #[default]
    Stop,
    To(&'a str),
    If(&'a str, &'a str, &'a str),
    Switch {
        bits: u32,
        value: &'a str,
        default: &'a str,
        cases: Vec<(Int, &'a str)>,
    },
}

#[derive(Default)]
pub struct Block<'a> {
    pub defs: Vec<&'a str>,
    pub tests: Vec<usize>,
    pub assumed: Vec<&'a str>,
    pub divisors: Vec<(u32, &'a str)>,
    pub end: End<'a>,
    pub incoming: Vec<&'a str>,
    pub out: Vec<&'a str>,
}

pub struct Loop<'a> {
    pub inside: Set<&'a str>,
    pub back: Vec<&'a str>,
}

#[derive(Default)]
pub struct Code<'a> {
    pub blocks: IndexMap<&'a str, Block<'a>>,
    pub defs: IndexMap<&'a str, Op<'a>>,
    pub home: Map<&'a str, &'a str>,
    pub quotients: Map<(u32, &'a str, &'a str), &'a str>,
    pub order: Vec<&'a str>,
    pub above: Map<&'a str, &'a str>,
    pub loops: Map<&'a str, Loop<'a>>,
    symbols: Map<String, Atom>,
    names: Vec<String>,
}

impl<'a> Code<'a> {
    pub fn atom(&self, name: &str) -> Atom {
        self.symbols[name]
    }
    pub fn name(&self, id: Atom) -> &str {
        &self.names[id as usize]
    }

    pub fn new(text: &'a str, entry: &'a str) -> Self {
        let mut code = Self::default();
        let mut name = entry;
        let mut ended = true;
        let mut waiting = false;
        let mut names = BTreeSet::new();
        for raw in text.lines().skip(1) {
            let line = raw.split(" ; preds").next().unwrap().trim();
            if line.is_empty() || line == "}" {
                continue;
            }
            if let Some(c) = rx!(r#"^("[^"]*"|[-\w.$]+):"#).captures(line) {
                assert!(ended && !waiting, "missing terminator before {line}");
                name = c.get(1).unwrap().as_str();
                assert!(!code.blocks.contains_key(name), "duplicate label");
                ended = false;
                continue;
            }
            let block = code.blocks.entry(name).or_default();
            if waiting {
                if line == "]" {
                    waiting = false;
                    continue;
                }
                let (_, [v, to]) = rx!(r"^i\d+ (-?\d+), label %(.+)$")
                    .captures(line)
                    .expect("invalid switch")
                    .extract();
                if let End::Switch { bits, cases, .. } = &mut block.end {
                    cases.push((Int::unsigned(v, *bits).unwrap(), to));
                }
                continue;
            }
            let rest = if let Some((reg, rest)) =
                line.split_once(" = ").filter(|(r, _)| r.starts_with('%'))
            {
                let op = Op::read(rest);
                if matches!(op.op, "udiv" | "urem") && op.args[1].starts_with('%') {
                    block.divisors.push((op.bits, op.args[1]));
                    if op.op == "udiv" {
                        code.quotients
                            .entry((op.bits, op.args[0], op.args[1]))
                            .or_insert(reg);
                    }
                }
                names.insert(reg.to_owned());
                names.extend(op.args.iter().map(|s| s.to_string()));
                // A phi's is what it is a multiple of, at the head of a loop.
                if matches!(op.op, "and" | "urem" | "phi") {
                    names.insert(format!("/{reg}"));
                }
                code.defs.insert(reg, op);
                code.home.insert(reg, name);
                block.defs.push(reg);
                rest
            } else {
                line
            };
            ended = true;
            if let Some(c) = rx!(r"^switch (i\d+) (\S+), label %(\S+) \[").captures(rest) {
                let (_, [ty, value, default]) = c.extract();
                names.insert(value.to_owned());
                block.end = End::Switch {
                    bits: bits(ty),
                    value,
                    default,
                    cases: vec![],
                };
                waiting = !rest.ends_with(']');
            } else if let Some(c) = rx!(r"^br i1 (\S+), label %(.+?), label %(\S+)").captures(rest)
            {
                let (_, [cond, yes, no]) = c.extract();
                names.insert(cond.to_owned());
                block.end = End::If(cond, yes, no);
            } else if let Some(c) = rx!(r"^br label %(\S+)").captures(rest) {
                block.end = End::To(c.get(1).unwrap().as_str());
            } else if !rx!(r"^(ret|unreachable)\b").is_match(rest) {
                ended = false;
                if let Some(c) = rx!(r"@llvm\.assume\(i1 (?:noundef )?(\S+?)\)").captures(rest) {
                    let r = c.get(1).unwrap().as_str();
                    names.insert(r.to_owned());
                    block.assumed.push(r);
                }
                if let Some(c) = rx!(r"@rws\.unproved\.(\d+)\(\)").captures(rest) {
                    block.tests.push(c[1].parse().unwrap());
                }
            }
        }
        assert!(ended && !waiting, "missing terminator in {name}");
        for name in code.blocks.keys().copied().collect::<Vec<_>>() {
            let mut targets = Vec::new();
            match &code.blocks[name].end {
                End::To(dest) => targets.push(*dest),
                End::If(_, yes, no) => targets.extend([*yes, *no]),
                End::Switch { default, cases, .. } => {
                    targets.push(*default);
                    targets.extend(cases.iter().map(|(_, to)| *to));
                }
                End::Stop => (),
            }
            let mut seen = Set::default();
            for target in targets {
                if seen.insert(target) {
                    code.blocks
                        .get_mut(target)
                        .expect("unknown target")
                        .incoming
                        .push(name);
                    code.blocks[name].out.push(target);
                }
            }
        }
        code.order();
        names.extend(code.loops.keys().map(|n| format!("#{n}")));
        code.names = names.into_iter().collect();
        code.symbols = code
            .names
            .iter()
            .enumerate()
            .map(|(i, n)| (n.clone(), i as Atom))
            .collect();
        code
    }

    fn order(&mut self) {
        let first = *self.blocks.first().expect("empty function").0;
        let mut seen = Set::from_iter([first]);
        let mut stack = vec![(first, self.blocks[first].out.iter())];
        while let Some((_, edges)) = stack.last_mut() {
            if let Some(&to) = edges.next() {
                if seen.insert(to) {
                    stack.push((to, self.blocks[to].out.iter()));
                }
            } else {
                self.order.push(stack.pop().unwrap().0);
            }
        }
        self.order.reverse();
        let place: Map<_, _> = self
            .order
            .iter()
            .enumerate()
            .map(|(i, &b)| (b, i))
            .collect();
        // Immediate dominators, iterating in reverse postorder.
        self.above.insert(first, first);
        loop {
            let mut changed = false;
            for &name in self.order.iter().skip(1) {
                let mut incoming = self.blocks[name]
                    .incoming
                    .iter()
                    .copied()
                    .filter(|n| self.above.contains_key(n));
                let mut a = incoming.next().unwrap();
                for mut b in incoming {
                    while a != b {
                        while place[a] > place[b] {
                            a = self.above[a];
                        }
                        while place[b] > place[a] {
                            b = self.above[b];
                        }
                    }
                }
                changed |= self.above.insert(name, a) != Some(a);
            }
            if !changed {
                break;
            }
        }
        for &name in &self.order {
            let back: Vec<_> = self.blocks[name]
                .incoming
                .iter()
                .copied()
                .filter(|&b| place.contains_key(b) && self.leads(name, b))
                .collect();
            if back.is_empty() {
                continue;
            }
            let mut inside = Set::from_iter([name]);
            let mut todo = back.clone();
            while let Some(b) = todo.pop() {
                if inside.insert(b) {
                    todo.extend(
                        self.blocks[b]
                            .incoming
                            .iter()
                            .copied()
                            .filter(|n| place.contains_key(n)),
                    );
                }
            }
            self.loops.insert(name, Loop { inside, back });
        }
    }

    pub fn leads(&self, name: &str, mut other: &'a str) -> bool {
        while other != name && self.above[other] != other {
            other = self.above[other];
        }
        other == name
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn quoted_phi() {
        let op = Op::read(r#"phi ptr [ inttoptr (i64 32 to ptr), %a ], [ null, %"b c" ]"#);
        assert_eq!(
            op.incoming().collect::<Vec<_>>(),
            [("inttoptr (i64 32 to ptr)", "a"), ("null", "\"b c\"")]
        );
    }

    #[test]
    fn intrinsic_with_range_on_argument() {
        let op = Op::read(
            "call i64 @llvm.umin.i64(i64 range(i64 1024, 4503599627370497) %2, i64 65536)",
        );
        assert_eq!(op.args, ["%2", "65536"]);
    }

    #[test]
    fn loop_and_dead_block() {
        let text = r#"define void @f(i1 %0) {
 br label %loop
loop:
 br i1 %0, label %loop, label %done
done:
 ret void
dead:
 unreachable
}"#;
        let entry = entry_label(text);
        let code = Code::new(text, &entry);
        assert_eq!(code.order, ["1", "loop", "done"]);
        assert_eq!(code.loops["loop"].back, ["loop"]);
    }
}
