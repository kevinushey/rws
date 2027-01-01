//! Resolve a note in the scope of a definition, call, or struct field.
use super::*;
use expression::Expr;

#[derive(Clone, Copy)]
pub(super) enum Lookup<'a> {
    Parameters,
    Constant,
    Call(&'a Signature, &'a [&'a str]),
    Field {
        base: &'a str,
        structure: &'a str,
        field: &'a str,
        change: Option<(&'a str, &'a str)>,
    },
}

pub(super) fn initializers(notes: &Notes) -> impl Iterator<Item = (&str, &str)> {
    notes
        .iter()
        .filter_map(|s| s.strip_prefix("initializes:"))
        .map(|s| s.split_once('.').unwrap_or((s, "")))
}
pub(super) fn takes(notes: &Notes) -> impl Iterator<Item = (&str, &str)> {
    notes
        .iter()
        .filter_map(|s| s.strip_prefix("takes:"))
        .map(|s| {
            let (name, text) = s.split_once('=').unwrap_or((s, ""));
            (name.trim(), text)
        })
}

static EMPTY: Notes = Notes::new();
impl<'a> Body<'a> {
    pub(super) fn notes(&self, name: &str) -> &'a Notes {
        self.lib
            .functions
            .get(&self.module.key(name))
            .unwrap_or(&EMPTY)
    }

    pub(super) fn field_notes(&self, structure: &str, field: &str) -> &'a Notes {
        self.lib
            .fields
            .get(&format!("{}.{field}", tag(structure)))
            .unwrap_or(&EMPTY)
    }

    pub(super) fn signature(&self, name: &str) -> Option<&'a Signature> {
        self.lib.signatures.get(&self.module.key(name))
    }

    pub(super) fn back(&self, name: &str) -> u64 {
        self.signature(name)
            .and_then(|s| s.result.bytes)
            .unwrap_or(1)
    }

    pub(super) fn member(&self, structure: &str, index: usize) -> Result<&'a str> {
        let body = self
            .module
            .bodies
            .get(format!("%{structure}").as_str())
            .with_context(|| format!("missing body for {structure}"))?;
        members(body)?
            .get(index)
            .copied()
            .with_context(|| format!("missing field {index} of {structure}"))
    }

    pub(super) fn read_field(&mut self, base: &str, structure: &str, name: &str) -> Result<String> {
        self.read_member(base, structure, name, false)
    }

    // With 'optional', a field of what may be a null pointer: what is
    // read then is of no use, and whoever reads it leaves it unused.
    fn read_member(
        &mut self,
        base: &str,
        structure: &str,
        name: &str,
        optional: bool,
    ) -> Result<String> {
        let (i, (_, ty)) = self
            .module
            .info
            .fields(structure)
            .iter()
            .enumerate()
            .find(|(_, f)| f.0 == name)
            .with_context(|| format!("unknown field {structure}.{name}"))?;
        if let Some(value) = self
            .lengths
            .get(&(self.same(base), structure.to_owned(), i))
        {
            return Ok(value.clone());
        }
        let kind = self.member(structure, i)?;
        let mut address = self.emit(format!(
            "getelementptr %{structure}, ptr {base}, i32 0, i32 {i}"
        ));
        if optional {
            ensure!(
                kind == "ptr"
                    || kind
                        .strip_prefix('i')
                        .and_then(|n| n.parse::<u32>().ok())
                        .is_some_and(|n| n <= 64),
                "a note reads {name} of a result, which is not a number"
            );
            let null = self.emit(format!("icmp eq ptr {base}, null"));
            address = self.emit(format!("select i1 {null}, ptr @rws.absent, ptr {address}"));
        }
        let value = self.emit(format!("load {kind}, ptr {address}"));
        Ok(if kind == "ptr" {
            self.emit(format!("ptrtoint ptr {value} to i64"))
        } else if kind == "i8" && ty.boolean {
            // Match the truncation Clang uses when reading a C _Bool.
            let bit = self.emit(format!("trunc i8 {value} to i1"));
            self.wide("i1", &bit, false)
        } else {
            self.wide(kind, &value, ty.signed)
        })
    }

    fn lookup(&mut self, scope: Lookup, path: &[String]) -> Result<String> {
        let name = path[0].as_str();
        if path.len() == 1 && name.starts_with("rws_constant_") {
            ensure!(
                self.module.globals.get(format!("@{name}").as_str()) == Some(&"i64"),
                "missing bounds constant {name}"
            );
            return Ok(self.emit(format!("load i64, ptr @{name}")));
        }
        let named = match scope {
            Lookup::Parameters => self.names.values().any(|p| p.0 == name),
            Lookup::Call(sig, _) => sig.params.iter().any(|p| p.0 == name),
            _ => true,
        };
        if !named && name == "result" {
            ensure!(
                path.len() == 2,
                "a note names result, and not a field of it"
            );
            let (ptr, structure, optional) = self
                .result
                .clone()
                .context("a note names result where no pointer to a struct is returned")?;
            return self.read_member(&ptr, &structure, &path[1], optional);
        }
        match scope {
            Lookup::Constant => bail!("the bound on an array field must be constant"),
            Lookup::Parameters => {
                ensure!(path.len() <= 2, "a note goes through more than one struct");
                let (&r, (_, ty)) = self
                    .names
                    .iter()
                    .find(|(_, p)| p.0 == name)
                    .with_context(|| format!("unknown parameter {name}"))?;
                let ty = ty.clone();
                let kind = first_type(
                    self.params
                        .iter()
                        .find(|p| last(p) == r)
                        .context("missing parameter type")?,
                );
                if path.len() == 1 {
                    Ok(self.wide(kind, r, ty.signed))
                } else {
                    self.read_field(r, &ty.structure, &path[1])
                }
            }
            Lookup::Call(sig, args) => {
                let i = sig
                    .params
                    .iter()
                    .position(|p| p.0 == name)
                    .with_context(|| format!("unknown argument {name}"))?;
                let arg = args
                    .get(
                        (args.len() + i)
                            .checked_sub(sig.params.len())
                            .context("missing argument")?,
                    )
                    .context("missing argument")?;
                let ty = &sig.params[i].1;
                let value = calls::argument_value(arg);
                if path.len() == 1 {
                    Ok(self.wide(first_type(arg), value, ty.signed))
                } else {
                    self.read_field(value, &ty.structure, path.last().unwrap())
                }
            }
            Lookup::Field {
                base,
                structure,
                field,
                change,
            } => {
                if let Some((kind, value)) = change.filter(|_| field == name) {
                    return Ok(self.wide(kind, value, false));
                }
                self.read_field(base, structure, name)
            }
        }
    }

    pub(super) fn expression(&mut self, text: &str, scope: Lookup, there: bool) -> Result<String> {
        let expr =
            expression::parse(text).with_context(|| format!("cannot read the note '{text}'"))?;
        self.emit_expr(&expr, scope, there)
    }

    fn emit_expr(&mut self, expr: &Expr, scope: Lookup, there: bool) -> Result<String> {
        match expr {
            Expr::Number(n) => Ok(n.clone()),
            Expr::Name(path) => self.lookup(scope, path),
            Expr::Binary(op, x, y) => {
                let a = self.emit_expr(x, scope, there)?;
                let b = self.emit_expr(y, scope, there)?;
                Ok(match *op {
                    "and" | "or" => self.emit(format!("{op} i1 {a}, {b}")),
                    "eq" | "ne" | "ult" | "ule" | "ugt" | "uge" => {
                        self.emit(format!("icmp {op} i64 {a}, {b}"))
                    }
                    _ => {
                        if let Some(value) = expression::fold(op, &a, &b)? {
                            return Ok(value);
                        }
                        let flags = if there && matches!(*op, "add" | "mul" | "shl") {
                            " nuw"
                        } else {
                            ""
                        };
                        // Dividing by zero is undefined, which would let clang
                        // take the divisor of a note to be nonzero from there on.
                        let b = if *op == "udiv" && b.parse::<u128>().is_err() {
                            let zero = self.emit(format!("icmp eq i64 {b}, 0"));
                            self.emit(format!("select i1 {zero}, i64 1, i64 {b}"))
                        } else {
                            b
                        };
                        self.emit(format!("{op}{flags} i64 {a}, {b}"))
                    }
                })
            }
        }
    }

    pub(super) fn sized<'b>(
        &mut self,
        r: &str,
        notes: impl IntoIterator<Item = &'b str>,
        ty: &Type,
        scope: Lookup,
    ) -> Result<Bounds> {
        for note in notes {
            if let Some(text) = note.strip_prefix("until:") {
                let Lookup::Field {
                    base,
                    structure,
                    field,
                    ..
                } = scope
                else {
                    bail!("until requires a field")
                };
                let end = self.read_field(base, structure, text)?;
                let start = self.read_field(base, structure, field)?;
                let ordered = self.emit(format!("icmp uge i64 {end}, {start}"));
                self.assume(ordered);
                return Ok(range(self.emit(format!("sub nuw i64 {end}, {start}"))));
            }
            if let Some(text) = note.strip_prefix("has:") {
                let mut n = self.expression(text, scope, true)?;
                if let Lookup::Field { base, field, .. } = scope {
                    if let Some(local) = self.local(base) {
                        let unset = self.unset(&local, text, field, "");
                        n = self.emit(format!("select i1 {unset}, i64 0, i64 {n}"));
                    }
                }
                let width = ty.bytes.unwrap_or(1);
                self.at_most(&n, MOST / width);
                return Ok(range(self.times(n, width, true)));
            }
        }
        if let Some(bytes) = ty.bytes.filter(|&n| n > 1) {
            self.single.insert(r.into(), bytes);
        }
        Ok(range(self.unknown()))
    }

    pub(super) fn enter(&mut self) -> Result<()> {
        let notes = self.notes(self.name);
        for (param, field) in initializers(notes) {
            let Some((&r, (_, ty))) = self.names.iter().find(|(_, p)| p.0 == param) else {
                bail!("cannot initialize {param}->{field}")
            };
            ensure!(
                self.field_notes(&ty.structure, field).contains("fixed")
                    && !ty.constant
                    && !notes.contains(&format!("steady:{param}")),
                "cannot initialize {param}->{field}"
            );
            self.initializes.insert((r.to_owned(), field.to_owned()));
        }
        for (r, (name, ty)) in self.names.clone() {
            if notes.contains(&format!("steady:{name}")) {
                let kind = format!("%{}", ty.structure);
                let copy = beside(r, "steady");
                self.out.push(format!("  {copy} = alloca {kind}"));
                self.copy(&kind, r, &copy)?;
                self.steady.insert(r.into(), copy);
            }
        }
        self.structs_here();
        self.entry_lengths()?;
        self.begin_elements()?;
        for i in 0..self.params.len() {
            let param = self.params[i];
            if !param.starts_with("ptr") {
                continue;
            }
            let r = last(param);
            let (name, ty) = self.names.get(r).cloned().unwrap_or_default();
            let sizes: Vec<_> = takes(notes)
                .filter(|&(p, _)| p == name)
                .map(|(_, s)| format!("has:{s}"))
                .collect();
            let at = if let Some(c) = rx!(r"\b(?:sret|byval)\((.+?)\)(?: |$)").captures(param) {
                range(Self::bytes(&c[1]))
            } else if let Some(bytes) = ty.indirect {
                range(bytes.to_string())
            } else {
                let size =
                    self.sized(r, sizes.iter().map(String::as_str), &ty, Lookup::Parameters)?;
                if sizes.is_empty() && self.module.internal.contains(self.name) {
                    self.receive(self.name, &i.to_string())
                } else {
                    size
                }
            };
            self.size.insert(r.into(), at);
        }
        for note in notes {
            if let Some(text) = note.strip_prefix("preserves:") {
                let before = if self.untouched(text) {
                    None
                } else {
                    Some(self.expression(text, Lookup::Parameters, false)?)
                };
                self.incoming.insert(text.to_owned(), before);
            }
            if let Some(text) = note.strip_prefix("requires:") {
                let cond = self.expression(text, Lookup::Parameters, true)?;
                self.assume(cond);
            }
        }
        Ok(())
    }

    // Copy members individually so padding cannot hide the fields from Clang.
    fn copy(&mut self, kind: &str, from: &str, to: &str) -> Result<()> {
        if let Some(body) = self
            .module
            .bodies
            .get(kind)
            .filter(|s| s.starts_with('{') || s.starts_with("<{"))
        {
            for (i, member) in members(body)?.into_iter().enumerate() {
                let [s, d] = [from, to]
                    .map(|p| self.emit(format!("getelementptr {kind}, ptr {p}, i32 0, i32 {i}")));
                self.copy(member, &s, &d)?;
            }
        } else {
            let v = self.emit(format!("load {kind}, ptr {from}"));
            self.out.push(format!("  store {kind} {v}, ptr {to}"));
        }
        Ok(())
    }

    // Check the unsigned byte distance. Keep the original allocation
    // and offset tracking independent of this numerical postcondition.
    pub(super) fn advance_limit(
        &mut self,
        kind: &str,
        value: &str,
        text: &str,
        scope: Lookup,
    ) -> Result<String> {
        ensure!(
            kind == "ptr" && !value.is_empty(),
            "an advance needs a pointer result"
        );
        let (param, limit) = text.split_once('=').context("missing advance limit")?;
        let start = self.expression(param, scope, false)?;
        let end = self.wide("ptr", value, false);
        let delta = self.emit(format!("sub i64 {end}, {start}"));
        let limit = self.expression(limit, scope, false)?;
        Ok(self.emit(format!("icmp ule i64 {delta}, {limit}")))
    }

    pub(super) fn result_limit(
        &mut self,
        kind: &str,
        value: &str,
        text: &str,
        scope: Lookup,
        minimum: bool,
    ) -> Result<String> {
        ensure!(
            matches!(kind, "i8" | "i16" | "i32" | "i64") && !value.is_empty(),
            "a return bound needs an integer result"
        );
        // Use the actual bit width even for negative LLVM literals such
        // as i32 -1, which is UINT_MAX in the unsigned return type.
        let n = if kind == "i64" {
            value.to_owned()
        } else {
            self.emit(format!("zext {kind} {value} to i64"))
        };
        let limit = self.expression(text, scope, false)?;
        if minimum {
            let zero = self.emit(format!("icmp eq i64 {n}, 0"));
            let enough = self.emit(format!("icmp uge i64 {n}, {limit}"));
            Ok(self.emit(format!("or i1 {zero}, {enough}")))
        } else {
            Ok(self.emit(format!("icmp ule i64 {n}, {limit}")))
        }
    }

    // The struct that this function returns a pointer to, for its notes.
    fn returned(&self, rest: &str) -> Option<(String, String, bool)> {
        let ptr = rest.strip_prefix("ptr ")?;
        let structure = &self.signature(self.name)?.result.structure;
        (!structure.is_empty()).then(|| (ptr.to_owned(), structure.clone(), true))
    }

    pub(super) fn ret(&mut self, line: &str, rest: &str) -> Result<()> {
        for note in self.notes(self.name) {
            let Some((kind, text)) = note.split_once(':') else {
                continue;
            };
            if kind == "preserves" {
                let ok = if let Some(before) = self.incoming[text].clone() {
                    let after = self.expression(text, Lookup::Parameters, false)?;
                    self.emit(format!("icmp eq i64 {after}, {before}"))
                } else {
                    "true".into()
                };
                self.claim(
                    &ok,
                    &format!("returns after changing {text}, and so reaches"),
                );
                continue;
            }
            if kind == "advance" {
                let ok =
                    self.advance_limit(first_type(rest), last(rest), text, Lookup::Parameters)?;
                self.claim(&ok, "advances farther than its note says, and so reaches");
                continue;
            }
            if matches!(kind, "limit" | "minimum") {
                let minimum = kind == "minimum";
                let ok = self.result_limit(
                    first_type(rest),
                    last(rest),
                    text,
                    Lookup::Parameters,
                    minimum,
                )?;
                let what = if minimum {
                    "returns a nonzero size below its minimum, and so reaches"
                } else {
                    "returns more than its note says, and so reaches"
                };
                self.claim(&ok, what);
                continue;
            }
            if !matches!(kind, "returns" | "iftrue" | "ensures") {
                continue;
            }
            // A note on a field of the result says that there is a result.
            let named = rx!(r"\bresult\b").is_match(text) && kind != "returns";
            self.result = self.returned(rest).filter(|_| named);
            let mut said = self.expression(text, Lookup::Parameters, true)?;
            if let Some((ptr, _, _)) = self.result.take() {
                let null = self.emit(format!("icmp eq ptr {ptr}, null"));
                said = self.emit(format!("select i1 {null}, i1 false, i1 {said}"));
            }
            if kind == "returns" {
                let ptr = rest
                    .strip_prefix("ptr ")
                    .context("expected pointer return")?;
                let null = self.emit(format!("icmp eq ptr {ptr}, null"));
                self.trace_pointer(ptr);
                let at = self.bounds(ptr);
                let need = self.emit(format!("select i1 {null}, i64 0, i64 {said}"));
                self.test_elements(
                    at,
                    &need,
                    self.back(self.name),
                    "returns less than it says, or",
                    None,
                );
            } else {
                if kind == "iftrue" {
                    said = self.emit(format!("select i1 {}, i1 {said}, i1 true", last(rest)));
                }
                self.claim(&said, "returns where what it ensures is not so, of");
            }
        }
        if let Some(ptr) = rest
            .strip_prefix("ptr ")
            .filter(|_| self.module.internal.contains(self.name))
        {
            self.pass(self.name, "back", ptr);
        }
        self.out.push(line.into());
        Ok(())
    }
}
