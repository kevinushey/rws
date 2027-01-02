//! The functions that the ones named can come to.
use super::{Report, Source};
use anyhow::{bail, Result};
use rustc_hash::{FxHashMap as Map, FxHashSet as Set};

// A function or a global that only its own source can name goes with that
// source, and any other with "".
type Symbol<'a> = (&'a str, &'a str);

// Not what the compiler keeps for itself: its list of annotations names
// every function that has a note.
fn named(text: &str) -> impl Iterator<Item = &str> {
    rx!(r#"@("[^"]*"|[-\w.$]+)"#)
        .find_iter(text)
        .map(|m| m.as_str()[1..].trim_matches('"'))
        .filter(|name| !name.starts_with("llvm."))
}

fn local(head: &str) -> bool {
    head.split_whitespace()
        .any(|word| word == "internal" || word == "private")
}

// The name that a line defines, and whether only this source can name it.
pub(super) fn defines(line: &str) -> Option<(&str, bool)> {
    if line.starts_with("define ") {
        let head = line.split('@').next()?;
        Some((named(line).next()?, local(head)))
    } else if line.starts_with('@') && !line.starts_with("@llvm.") {
        let (_, value) = line.split_once(" = ")?;
        Some((named(line).next()?, local(value.split('@').next()?)))
    } else {
        None
    }
}

impl Report {
    /// Leave out the checks of functions that none of `roots` can come to.
    /// A function counts as called by whatever names it, in its code or in
    /// a table, so that one handed on to be called later is not missed.
    pub fn only_from(&mut self, sources: &[Source], roots: &[String]) -> Result<()> {
        let mut own: Map<&str, Set<&str>> = Map::default();
        let mut functions: Set<Symbol> = Set::default();
        for s in sources {
            let locals = own.entry(&s.name).or_default();
            for line in s.text.lines() {
                if let Some((name, true)) = defines(line) {
                    locals.insert(name);
                }
            }
        }
        let key = |source: &str, name: &str| -> (String, String) {
            let source = if own[source].contains(name) {
                source
            } else {
                ""
            };
            (source.into(), name.into())
        };

        let mut names: Map<(String, String), Set<(String, String)>> = Map::default();
        for s in sources {
            let mut current = None;
            for line in s.text.lines() {
                if let Some((name, _)) = defines(line) {
                    let symbol = key(&s.name, name);
                    if line.starts_with("define ") {
                        functions.insert((&s.name, name));
                        current = Some(symbol);
                    } else {
                        let (_, value) = line.split_once(" = ").unwrap();
                        names
                            .entry(symbol)
                            .or_default()
                            .extend(named(value).map(|n| key(&s.name, n)));
                    }
                } else if line == "}" {
                    current = None;
                } else if let Some(from) = &current {
                    let code = line.split(", !dbg").next().unwrap();
                    if code.contains('@') {
                        names
                            .entry(from.clone())
                            .or_default()
                            .extend(named(code).map(|n| key(&s.name, n)));
                    }
                }
            }
        }

        let mut todo = Vec::new();
        for root in roots {
            let found: Vec<_> = functions
                .iter()
                .filter(|f| f.1 == root)
                .map(|f| key(f.0, f.1))
                .collect();
            if found.is_empty() {
                bail!("no function is named {root}");
            }
            todo.extend(found);
        }
        let mut reached = Set::default();
        while let Some(symbol) = todo.pop() {
            if let Some(next) = names.get(&symbol) {
                todo.extend(next.iter().filter(|n| !reached.contains(*n)).cloned());
            }
            reached.insert(symbol);
        }

        self.profile
            .retain(|(file, name), _| reached.contains(&key(file, name)));
        self.limits
            .retain(|(file, name, _)| reached.contains(&key(file, name)));
        for f in &mut self.files {
            let outside: Set<usize> = f
                .checks
                .iter()
                .enumerate()
                .filter(|(_, c)| !reached.contains(&key(&f.name, &c.function)))
                .map(|(i, _)| i)
                .collect();
            for set in [
                &mut f.clang,
                &mut f.left,
                &mut f.conditional,
                &mut f.sizeless,
            ] {
                set.retain(|i| !outside.contains(i));
            }
            f.outside = outside;
        }
        Ok(())
    }
}
