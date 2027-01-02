//! Instrument one function. Each pointer has an offset and an object size,
//! both in bytes. For local pointer slots we track the pair in shadow slots.
pub(super) mod across;
mod calls;
mod elements;
mod fields;
mod held;
mod locals;
mod notes;
mod pointers;
mod preserve;
use super::*;

type Definitions<'a> = IndexMap<&'a str, (&'a str, String)>;
type FieldKey = (String, String);
type Start = (String, String, String);

pub(super) struct Body<'a> {
    module: &'a Module<'a>,
    lib: &'a Library,
    output: &'a mut Output,
    pass: Pass<'a>,
    file: String,
    name: &'a str,
    lines: &'a [&'a str],
    params: Vec<&'a str>,
    names: IndexMap<&'a str, (&'a str, Type)>,
    return_storage: Option<&'a str>,
    defs: Definitions<'a>,
    stored: Map<String, Vec<String>>,
    escapes: Set<String>,
    // Locals that a pointer to was stored, or went through a join.
    loose: Set<String>,
    followed: IndexMap<String, String>,
    // Locals with a scope, which clang marks the start of.
    scoped: Set<String>,
    // Pointers that a call or a load in the first block gives, by the line.
    early: Map<String, usize>,
    // Those that a local pointer to a struct is set to, once.
    reached: Map<String, usize>,
    // What a note's 'result' is: the pointer returned and its struct, and
    // whether it may be null, as it may where the function returns it.
    result: Option<(String, String, bool)>,
    // What a note's 'result' is by itself: the type and the value of what
    // is returned, and whether it is signed.
    returned: Option<(String, String, bool)>,
    arrays: Set<String>,
    moving: Map<String, bool>,
    size: Map<String, Bounds>,
    runtime: Map<String, String>,
    unknowns: Set<String>,
    single: Map<String, u64>,
    each: IndexMap<String, String>,
    elements: Map<String, elements::Array>,
    // Where each register is used, once something asks.
    uses: Option<Map<String, Vec<usize>>>,
    // The struct that the address of a member is to.
    typed: Map<String, String>,
    // Arrays of a field that a call is given, with the bound at the call.
    lent: Vec<(String, String, String, String, String)>,
    steady: Map<String, String>,
    initializes: Set<FieldKey>,
    // None when tracing uses has already proved the field untouched.
    incoming: Map<String, Option<String>>,
    started: Map<Start, (Bounds, String)>,
    paired: Option<(usize, String, String)>,
    // While a note is checked: whether each sum, product and shift of it
    // so far came to more than 64 bits hold.
    wraps: Option<Vec<String>>,
    // Whether the part of a note that is read now makes the note so by
    // being so: not under a '!', a comparison or the test of a '?:'.
    positive: bool,
    here: Vec<FieldKey>,
    accessed: Set<String>,
    used: Map<String, Set<String>>,
    dimensions: Map<String, Set<String>>,
    lengths: Map<(String, String, usize), String>,
    rooms: Vec<(String, String)>,
    across: across::Across,
    block: String,
    ends: Map<String, String>,
    index: usize,
    line: usize,
    count: usize,
    out: Vec<String>,
}

fn beside(register: &str, part: &str) -> String {
    format!("%rws.{part}.{}", bare(register))
}
fn last(text: &str) -> &str {
    text.rsplit(' ').next().unwrap()
}
fn parts(line: &str) -> Option<(&str, &str, &str)> {
    let m = rx!(r"^\s+(?:(%[-\w.]+) = )?(\w+) ?(.*)").captures(line)?;
    Some((
        m.get(1).map_or("", |v| v.as_str()),
        m.get(2)?.as_str(),
        m.get(3)?.as_str(),
    ))
}
fn label(line: &str) -> Option<&str> {
    rx!(r#"^([-\w.$"]+):"#)
        .captures(line)?
        .get(1)
        .map(|m| m.as_str())
}
fn range(n: impl Into<String>) -> Bounds {
    ["0".into(), n.into()]
}

impl<'a> Body<'a> {
    pub(super) fn write(
        module: &'a Module<'a>,
        lib: &'a Library,
        output: &'a mut Output,
        pass: Pass<'a>,
        head: &'a str,
        lines: &'a [&'a str],
    ) -> Result<()> {
        let (name, begin, end) = function(head)?;
        let params: Vec<_> = crate::ir::split_arguments(&head[begin..end])
            .filter(|p| *p != "...")
            .collect();
        let scope = metadata::debug_id(&head[end..]);
        let info = &module.info;
        let path = info.get(info.get(scope, "file"), "filename");
        let file = if path.is_empty() {
            module.file.to_owned()
        } else {
            path.replace("\\5C", "/")
                .rsplit(['/', '\\'])
                .next()
                .unwrap()
                .to_owned()
        };
        let return_storage = params.iter().find(|p| p.contains("sret(")).map(|p| last(p));
        let mut b = Self {
            module,
            lib,
            output,
            pass,
            file,
            name,
            lines,
            params,
            return_storage,
            names: IndexMap::new(),
            defs: IndexMap::new(),
            stored: Map::default(),
            escapes: Set::default(),
            loose: Set::default(),
            followed: IndexMap::new(),
            scoped: Set::default(),
            early: Map::default(),
            reached: Map::default(),
            result: None,
            returned: None,
            arrays: Set::default(),
            moving: Map::default(),
            size: Map::default(),
            runtime: Map::default(),
            unknowns: Set::default(),
            single: Map::default(),
            each: IndexMap::new(),
            elements: Map::default(),
            uses: None,
            typed: Map::default(),
            lent: vec![],
            steady: Map::default(),
            initializes: Set::default(),
            incoming: Map::default(),
            started: Map::default(),
            paired: None,
            wraps: None,
            positive: true,
            here: vec![],
            accessed: Set::default(),
            used: Map::default(),
            dimensions: Map::default(),
            lengths: Map::default(),
            rooms: vec![],
            across: across::Across::default(),
            block: String::new(),
            ends: Map::default(),
            index: 0,
            line: 0,
            count: 0,
            out: vec![],
        };
        let before = b.output.checks.len();
        if let Err(error) = b.annotate(head) {
            b.blind(head, before, &error);
        }
        b.finish();
        Ok(())
    }

    fn annotate(&mut self, head: &'a str) -> Result<()> {
        self.inspect()?;
        self.header(head)?;
        let mut first = true;
        for (i, &line) in self.lines.iter().enumerate() {
            self.index = i;
            if first && line.starts_with(char::is_whitespace) {
                first = false;
                self.enter()?;
            }
            self.instruction(line)?;
        }
        Ok(())
    }

    // A function that cannot be instrumented, most often for a note that
    // cannot be read where it applies, is left as clang wrote it, behind
    // one test that always fails: nothing in it is checked, and the
    // other functions of the source still are.
    fn blind(&mut self, head: &str, before: usize, error: &anyhow::Error) {
        self.output.checks.truncate(before);
        self.output.sizeless.retain(|&i| i < before);
        self.output.origins.retain(|&i, _| i < before);
        self.output.indices.retain(|&i, _| i < before);
        self.out.clear();
        self.ends.clear();
        self.block.clear();
        if self.line == 0 {
            self.line = self.module.info.line(head);
        }
        let why = error
            .chain()
            .map(ToString::to_string)
            .collect::<Vec<_>>()
            .join(": ");
        let what = format!("cannot be checked ({why}), and so reaches");
        self.out.push(clean(head).into_owned());
        let mut first = true;
        for &line in self.lines {
            if line.trim().is_empty() || line.trim_start().starts_with("#dbg") {
                continue;
            }
            if let Some(name) = label(line) {
                self.block = name.to_owned();
                self.out.push(line.to_owned());
                continue;
            }
            if first {
                first = false;
                self.claim("false", &what);
            }
            self.out.push(clean(line).into_owned());
        }
    }

    fn header(&mut self, head: &str) -> Result<()> {
        let mut head = clean(head).into_owned();
        let inline = rx!(r" #(\d+)")
            .captures_iter(&head)
            .any(|c| self.module.inline.contains(&c[1]));
        if !inline
            && (!self.module.internal.contains(self.name) || !self.notes(self.name).is_empty())
        {
            let at = function(&head)?.2 + 1;
            let suffix = &head[at..];
            let skip = rx!(r"^ (?:local_)?unnamed_addr")
                .find(suffix)
                .map_or(0, |m| m.end());
            head.insert_str(at + skip, " noinline");
        }
        let structs: Set<_> = self
            .names
            .iter()
            .filter_map(|(&r, (_, ty))| ty.composite.then_some(r))
            .collect();
        if !structs.is_empty() {
            head = rx!(r"\bptr ((?:\w+(?:\(\d+\))? )*(%[-\w.]+))([,)])")
                .replace_all(&head, |c: &regex::Captures| {
                    if structs.contains(&c[2]) && !c[1].starts_with("noalias") {
                        format!("ptr noalias {}{}", &c[1], &c[3])
                    } else {
                        c[0].to_owned()
                    }
                })
                .into_owned();
        }
        self.out.push(head);
        Ok(())
    }

    // Pointer phi inputs can refer to later blocks. Fill them in now,
    // and redirect all phi edges to the last split of each predecessor.
    fn finish(&mut self) {
        if let Some(end) = self.ends.remove("") {
            let numbered = self.params.iter().all(|p| rx!(r"%\d+$").is_match(p));
            let first = if numbered {
                self.params.len().to_string()
            } else {
                String::new()
            };
            self.ends.insert(first, end);
        }
        for line in &self.out {
            if line.contains(" = phi ") {
                let sizes = rx!(r"<([01]) ([^>]+)>").replace_all(line, |c: &regex::Captures| {
                    self.size
                        .get(&c[2])
                        .map_or_else(|| "0".into(), |s| s[usize::from(&c[1] == "1")].clone())
                });
                let edges = rx!(r#"(\[ (?:[^\[\]]|\[[^\[\]]*\])+, )%([-\w.$"]*) \]"#).replace_all(
                    &sizes,
                    |c: &regex::Captures| {
                        if let Some(end) = self.ends.get(&c[2]) {
                            format!("{}%{end} ]", &c[1])
                        } else {
                            c[0].to_owned()
                        }
                    },
                );
                self.output.text.push_str(&edges);
            } else {
                self.output.text.push_str(line);
            }
            self.output.text.push('\n');
        }
        self.output.text.push_str("}\n");
    }

    fn instruction(&mut self, raw: &str) -> Result<()> {
        if raw.trim().is_empty() || raw.trim_start().starts_with("#dbg") {
            return Ok(());
        }
        if let Some(name) = label(raw) {
            self.block = name.to_owned();
            self.out.push(raw.to_owned());
            return Ok(());
        }
        self.line = self.module.info.line(raw);
        let line = clean(raw);
        let Some((r, op, rest)) = parts(&line) else {
            self.out.push(line.into_owned());
            return Ok(());
        };
        if !self.elements.is_empty() {
            self.check_each(r, op, rest)?;
        }
        match op {
            "alloca" => self.alloca(&line, r, rest),
            "load" => self.load(&line, r, rest)?,
            "store" => self.store(&line, rest)?,
            "getelementptr" => self.gep(&line, r, rest)?,
            "phi" => self.phi(&line, r, rest),
            "select" => self.select(&line, r, rest),
            "call" => self.call(&line, r, rest)?,
            "ret" => self.ret(&line, rest)?,
            _ => self.out.push(line.into_owned()),
        }
        Ok(())
    }

    fn named(&mut self, name: &str, text: impl std::fmt::Display) -> String {
        self.count += 1;
        let r = format!("%rws.{name}.{}", self.count);
        self.out.push(format!("  {r} = {text}"));
        r
    }

    fn emit(&mut self, text: impl std::fmt::Display) -> String {
        self.named("v", text)
    }

    fn wide(&mut self, kind: &str, value: &str, signed: bool) -> String {
        if kind == "ptr" {
            return self.emit(format!("ptrtoint ptr {value} to i64"));
        }
        match value {
            "false" => return "0".into(),
            "true" => return "1".into(),
            _ => (),
        }
        // LLVM prints e.g. UINT8_MAX as i8 -1. A comparison with a
        // tag of 255 must see the value in the field's own width.
        let literal = !signed && kind.starts_with('i') && value.starts_with('-');
        if kind == "i64" || !value.starts_with('%') && !literal {
            return value.to_owned();
        }
        let op = if signed { "sext" } else { "zext" };
        self.emit(format!("{op} {kind} {value} to i64"))
    }

    fn times(&mut self, value: String, by: u64, nuw: bool) -> String {
        if by == 1 {
            return value;
        }
        if let Ok(x) = value.parse::<num_bigint::BigInt>() {
            return (x * by).to_string();
        }
        let flags = if nuw { "nuw " } else { "" };
        self.emit(format!("mul {flags}i64 {value}, {by}"))
    }

    fn plus(&mut self, a: String, b: String) -> String {
        if a == "0" {
            b
        } else if b == "0" {
            a
        } else {
            self.emit(format!("add i64 {a}, {b}"))
        }
    }

    fn bytes(kind: &str) -> String {
        match kind {
            "ptr" | "double" => "8".into(),
            "float" => "4".into(),
            _ => {
                if let Some(n) = kind.strip_prefix('i').and_then(|n| n.parse::<usize>().ok()) {
                    n.div_ceil(8).to_string()
                } else {
                    format!("ptrtoint (ptr getelementptr ({kind}, ptr null, i32 1) to i64)")
                }
            }
        }
    }

    fn assume(&mut self, condition: String) {
        self.out
            .push(format!("  call void @llvm.assume(i1 {condition})"));
    }

    fn at_most(&mut self, value: &str, most: u64) {
        if value.starts_with('%') {
            let condition = self.emit(format!("icmp ule i64 {value}, {most}"));
            self.assume(condition);
        }
    }

    fn unknown(&mut self) -> String {
        let r = self.named("unknown", "call i64 @rws.unknown()");
        self.unknowns.insert(r.clone());
        r
    }

    fn test(&mut self, at: Bounds, size: &str, what: &str, null: Option<&str>) {
        self.test_elements(at, size, 1, what, null);
    }

    fn test_elements(
        &mut self,
        [offset, extent]: Bounds,
        count: &str,
        width: u64,
        what: &str,
        null: Option<&str>,
    ) {
        let inside = self.emit(format!("icmp ule i64 {offset}, {extent}"));
        let left = self.emit(format!("sub i64 {extent}, {offset}"));
        // Compare in elements. Multiplying a proposed count by its
        // stride could wrap before we checked the claim.
        let room = if width == 1 {
            left
        } else {
            self.emit(format!("udiv i64 {left}, {width}"))
        };
        let enough = self.emit(format!("icmp ule i64 {count}, {room}"));
        let mut both = self.emit(format!("select i1 {inside}, i1 {enough}, i1 false"));
        if let Some(null) = null {
            both = self.emit(format!("select i1 {null}, i1 true, i1 {both}"));
        }
        if self.unknowns.contains(&extent) {
            self.output.sizeless.insert(self.output.checks.len());
        }
        self.claim(&both, what);
    }

    fn claim(&mut self, condition: &str, what: &str) {
        let n = self.output.checks.len();
        self.output.checks.push(Check {
            file: self.file.clone(),
            line: self.line,
            function: self.name.into(),
            what: what.into(),
        });
        // Keep ids stable across audit passes. Omit both edges of the
        // check, so reaching the next instruction implies nothing about it.
        if self.pass.skip(n) {
            return;
        }
        let both = if matches!(self.pass, Pass::Reach) {
            self.emit("call i1 @rws.maybe()")
        } else {
            condition.to_owned()
        };
        self.out.push(format!(
            r#"  br i1 {both}, label %rws.ok.{n}, label %rws.bad.{n}
rws.bad.{n}:
  call void @rws.unproved.{n}()
  unreachable
rws.ok.{n}:"#
        ));
        self.ends.insert(self.block.clone(), format!("rws.ok.{n}"));
    }
}
