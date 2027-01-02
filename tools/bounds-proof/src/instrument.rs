//! Annotate unoptimized LLVM with bounds checks before asking Clang and
//! the prover to remove the checks that cannot fail.
mod body;
mod discovery;
pub use discovery::Origin;
mod effects;
mod expression;
mod metadata;

use crate::ir::clean;
use anyhow::{bail, ensure, Context, Result};
use indexmap::IndexMap;
use metadata::{tag, DebugInfo, Signature, Type};
use rustc_hash::{FxHashMap as Map, FxHashSet as Set};
use std::collections::BTreeSet;

const NOTE: &str = "rws-bounds:";
const MOST: u64 = 1 << 60;
type Notes = BTreeSet<String>;
type Bounds = [String; 2];

#[derive(Clone, Copy, Default)]
pub(crate) enum Pass<'a> {
    #[default]
    Normal,
    Reach,
    Audit(&'a Set<usize>),
}

impl Pass<'_> {
    fn skip(self, i: usize) -> bool {
        matches!(self, Self::Audit(ids) if ids.contains(&i))
    }
}

#[derive(Clone, Default)]
pub(crate) struct Library {
    functions: Map<String, Notes>,
    fields: Map<String, Notes>,
    signatures: Map<String, Signature>,
    // The functions that something takes the address of, by their type:
    // what a call through a pointer of that type may be to.
    pointed: Map<String, BTreeSet<String>>,
    effects: effects::Effects,
}

#[derive(Default)]
pub(crate) struct Output {
    pub text: String,
    pub checks: Vec<Check>,
    pub sizeless: Set<usize>,
    pub origins: Map<usize, Origin>,
    pub indices: Map<usize, &'static str>,
    trace: bool,
    passed: BTreeSet<String>,
    tables: BTreeSet<String>,
    writes: Map<(String, usize, String), Option<Set<usize>>>,
}

#[derive(Clone, Debug, Eq, PartialEq, Ord, PartialOrd)]
pub struct Check {
    pub file: String,
    pub line: usize,
    pub function: String,
    pub what: String,
}

pub(crate) struct Module<'a> {
    file: &'a str,
    lines: Vec<&'a str>,
    info: DebugInfo<'a>,
    bodies: Map<&'a str, &'a str>,
    globals: Map<&'a str, &'a str>,
    definitions: Map<&'a str, usize>,
    internal: Set<&'a str>,
    inline: Set<&'a str>,
}

fn bare(name: &str) -> &str {
    name[1..].trim_matches('"')
}

fn first_type(text: &str) -> &str {
    let mut depth = 0;
    for (i, c) in text.char_indices() {
        match c {
            '(' | '[' | '{' | '<' => depth += 1,
            ')' | ']' | '}' | '>' => depth -= 1,
            ' ' | ',' if depth == 0 => return &text[..i],
            _ => (),
        }
    }
    text
}

// The type of a function as LLVM has it, from what comes before its name
// and from its parameters or arguments. Pointers all have one type, so
// this tells fewer functions apart than their C types do.
fn shape<'a>(before: &str, params: impl Iterator<Item = &'a str>) -> String {
    let before = before.trim_end();
    let mut depth = 0;
    let mut start = 0;
    for (i, c) in before.char_indices().rev() {
        match c {
            ')' | ']' | '}' | '>' => depth += 1,
            '(' | '[' | '{' | '<' => depth -= 1,
            ' ' if depth == 0 => {
                start = i + 1;
                break;
            }
            _ => (),
        }
    }
    let params: Vec<_> = params.map(first_type).collect();
    format!("{}({})", &before[start..], params.join(","))
}

fn members(body: &str) -> Result<Vec<&str>> {
    let body = body.trim().trim_start_matches('<').trim_end_matches('>');
    let inner = body
        .strip_prefix('{')
        .and_then(|s| s.strip_suffix('}'))
        .with_context(|| format!("expected a struct, got {body}"))?;
    Ok(crate::ir::split_arguments(inner).collect())
}

fn function(line: &str) -> Result<(&str, usize, usize)> {
    let found = rx!(r#"(@(?:"[^"]*"|[-\w.$?]+))\("#)
        .captures(line)
        .context("missing function name")?;
    let name = found.get(1).unwrap();
    let end = crate::ir::closing(line, name.end()).context("unbalanced parameter list")?;
    Ok((bare(name.as_str()), name.end() + 1, end))
}

impl<'a> Module<'a> {
    pub fn new(file: &'a str, text: &'a str) -> Result<Self> {
        let lines: Vec<_> = text.split('\n').collect();
        let mut m = Self {
            file,
            info: DebugInfo::new(&lines),
            lines,
            bodies: Map::default(),
            globals: Map::default(),
            definitions: Map::default(),
            internal: Set::default(),
            inline: Set::default(),
        };
        for (i, &line) in m.lines.iter().enumerate() {
            if line.starts_with('%') {
                if let Some((name, body)) = line.split_once(" = type ") {
                    m.bodies.insert(name, body);
                }
            } else if line.starts_with('@') {
                if let Some(c) = rx!(r#"^(@(?:"[^"]*"|[-\w.$?]+)) = .*?\b(?:global|constant) (.*)"#)
                    .captures(line)
                {
                    let (_, [symbol, ty]) = c.extract();
                    m.globals.insert(symbol, first_type(ty));
                }
            } else if line.starts_with("define ") {
                let name = function(line)?.0;
                m.definitions.insert(name, i);
                if line.starts_with("define internal") {
                    m.internal.insert(name);
                }
            } else if line.contains("alwaysinline") {
                if let Some((id, _)) = line
                    .strip_prefix("attributes #")
                    .and_then(|x| x.split_once(" = "))
                {
                    m.inline.insert(id);
                }
            }
        }
        Ok(m)
    }

    // Internal functions, including ones defined in a header, belong
    // only to the translation unit that defines them.
    fn key(&self, name: &str) -> String {
        if self.internal.contains(name) {
            format!("{}:{name}", self.file)
        } else {
            name.to_owned()
        }
    }

    pub fn defined_functions(&self) -> impl Iterator<Item = String> + '_ {
        self.definitions.keys().map(|name| self.key(name))
    }

    pub fn collect(&self, lib: &mut Library) {
        self.effects(&mut lib.effects);
        for (name, sig) in self.info.signatures() {
            lib.signatures.insert(self.key(name), sig);
        }
        let mut shapes = Map::default();
        for &line in &self.lines {
            if line.starts_with("define ") || line.starts_with("declare ") {
                if let Ok((name, begin, end)) = function(line) {
                    let before = &line[..line[..begin].rfind('@').unwrap_or(0)];
                    let params = crate::ir::split_arguments(&line[begin..end]);
                    shapes.insert(name, shape(before, params));
                }
            }
        }
        for &line in &self.lines {
            if ["define ", "declare ", "!", "@llvm."]
                .iter()
                .any(|s| line.starts_with(s))
            {
                continue;
            }
            for found in rx!(r#"@(?:"[^"]*"|[-\w.$?]+)"#).find_iter(line) {
                let name = bare(found.as_str());
                if line[found.end()..].starts_with('(') {
                    continue;
                }
                if let Some(shape) = shapes.get(name) {
                    lib.pointed
                        .entry(shape.clone())
                        .or_default()
                        .insert(self.key(name));
                }
            }
        }
        let mut strings = Map::default();
        for &line in &self.lines {
            if !line.starts_with('@') || !line.contains(NOTE) {
                continue;
            }
            if let Some((name, rest)) = line.split_once(" = ") {
                if let Some(c) = rx!(r#"constant \[\d+ x i8\] c"(.*?)""#).captures(rest) {
                    let decoded =
                        rx!(r"\\([0-9A-F]{2})").replace_all(&c[1], |m: &regex::Captures| {
                            char::from(u8::from_str_radix(&m[1], 16).unwrap()).to_string()
                        });
                    if let Some(note) = decoded.trim_end_matches('\0').strip_prefix(NOTE) {
                        strings.insert(name, note.to_owned());
                    }
                }
            }
        }
        let gep = rx!(
            r#"^\s+(%[-\w.]+) = getelementptr inbounds (?:nuw )?%([-\w."]+), ptr %[-\w.]+, i32 0, i32 (\d+)"#
        );
        let annotation = rx!(
            r#"^\s+(%[-\w.]+) = call ptr @llvm\.ptr\.annotation\.p0\.p0\(ptr (%[-\w.]+), ptr (@(?:"[^"]*"|[-\w.$?]+))"#
        );
        let mut fields = Map::default();
        for &line in &self.lines {
            if line.starts_with("@llvm.global.annotations") {
                for c in rx!(r#"\{ ptr (@(?:"[^"]*"|[-\w.$?]+)), ptr (@(?:"[^"]*"|[-\w.$?]+))"#)
                    .captures_iter(line)
                {
                    if let Some(note) = strings.get(&c[2]) {
                        lib.functions
                            .entry(self.key(bare(&c[1])))
                            .or_default()
                            .insert(note.clone());
                    }
                }
            } else if line.starts_with("define ") {
                fields.clear();
            } else if line.contains(" = getelementptr inbounds") {
                if let Some(c) = gep.captures(line) {
                    let (_, [r, structure, index]) = c.extract();
                    if let Some((name, _)) = self
                        .info
                        .fields(structure)
                        .get(index.parse::<usize>().unwrap())
                    {
                        fields.insert(r, format!("{}.{name}", tag(structure)));
                    }
                }
            } else if line.contains("@llvm.ptr.annotation.") {
                // a field of a global struct, which has no register for its address
                if let Some(c) = rx!(
                    r#"@llvm\.ptr\.annotation\.[^(]*\(ptr getelementptr inbounds (?:nuw )?\(%("?[-\w.]+"?), ptr @[-\w.$]+, i32 0, i32 (\d+)\), ptr (@(?:"[^"]*"|[-\w.$?]+))"#
                )
                .captures(line)
                {
                    let (_, [structure, index, symbol]) = c.extract();
                    let listed = self.info.fields(structure);
                    if let (Some((name, _)), Some(note)) =
                        (listed.get(index.parse::<usize>().unwrap()), strings.get(symbol))
                    {
                        lib.fields
                            .entry(format!("{}.{name}", tag(structure)))
                            .or_default()
                            .insert(note.clone());
                    }
                }
                // Clang can spell the same address as a byte offset.
                if let Some(c) = rx!(
                    r#"@llvm\.ptr\.annotation\.[^(]*\(ptr getelementptr inbounds (?:nuw )?\(i8, ptr @rws_r, i64 (\d+)\), ptr (@(?:"[^"]*"|[-\w.$?]+))"#
                )
                .captures(line)
                {
                    let (_, [offset, symbol]) = c.extract();
                    let name = self.info.runtime_offsets.get(&offset.parse::<usize>().unwrap());
                    if let (Some(name), Some(note)) = (name, strings.get(symbol)) {
                        lib.fields
                            .entry(format!("rws_runtime.{name}"))
                            .or_default()
                            .insert(note.clone());
                    }
                }
                if let Some(c) = annotation.captures(line) {
                    let (_, [r, base, symbol]) = c.extract();
                    if let Some(field) = fields.get(base).cloned() {
                        fields.insert(r, field.clone());
                        if let Some(note) = strings.get(symbol) {
                            lib.fields.entry(field).or_default().insert(note.clone());
                        }
                    }
                }
            }
        }
    }

    pub fn instrument(&self, lib: &Library, pass: Pass, trace: bool) -> Result<Output> {
        let mut out = Output {
            trace,
            ..Output::default()
        };
        let mut lines = self.lines.iter().copied();
        while let Some(line) = lines.next() {
            if line.starts_with("define ") {
                let body: Vec<_> = lines.by_ref().take_while(|s| *s != "}").collect();
                body::Body::write(self, lib, &mut out, pass, line, &body)
                    .with_context(|| format!("{}: {}", self.file, line))?;
            } else if !line.starts_with('!') {
                out.text.push_str(&clean(line));
                out.text.push('\n');
            }
        }
        // Check the actual initializer row by row. For ordinary lookups
        // keep the same symbol and type, but leave the contents opaque.
        // Otherwise Clang can replace tests of two fields by unrelated
        // tests of the index, losing their checked relationship.
        for table in &out.tables {
            let ty = self.globals[table.as_str()];
            let name = bare(table);
            out.text = out.text.replacen(
                &format!("\n{table} = "),
                &format!("\n{table} = external constant {ty}\n@rws.rows.{name} = "),
                1,
            );
        }
        // A save through a null parameter uses this private slot.
        // An alloca here makes clang split each save into branches,
        // multiplying the paths to consider in reachability mode.
        out.text.push_str(
            r#"@rws.absent = private global i64 0, align 8
declare i64 @rws.unknown() nounwind willreturn memory(inaccessiblemem: readwrite)
declare i1 @rws.maybe() nounwind willreturn memory(inaccessiblemem: readwrite)
declare i64 @rws.xlength(ptr) memory(none) nounwind willreturn
declare i32 @rws.typeof(ptr) memory(none) nounwind willreturn
"#,
        );
        if !out.text.contains("declare void @llvm.assume(") {
            out.text.push_str("declare void @llvm.assume(i1 noundef)\n");
        }
        for name in &out.passed {
            out.text
                .push_str(&format!("@{name} = internal global i64 0\n"));
        }
        for i in 0..out.checks.len() {
            out.text.push_str(&format!(
                "declare void @rws.unproved.{i}() noreturn nounwind cold\n"
            ));
        }
        out.text.pop();
        Ok(out)
    }
}
