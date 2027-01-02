//! Resolve a note in the scope of a definition, call, or struct field.
use super::*;
use expression::Expr;

// How a note reads a field.
#[derive(Clone, Copy, Eq, PartialEq)]
enum Reads {
    // a note of a field, which is looked at while a struct is being
    // filled: nothing is taken from what the other fields' notes say
    Field,
    // a note of a function
    Function,
    // a field of what may be a null pointer: what is read then is of no
    // use, and whoever reads it leaves it unused
    Optional,
}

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

// What a note can name: a whole number of at most 64 bits, or a pointer.
pub(super) fn whole(kind: &str) -> bool {
    kind == "ptr"
        || kind
            .strip_prefix('i')
            .and_then(|n| n.parse::<u32>().ok())
            .is_some_and(|n| n <= 64)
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
        self.read_member(base, structure, name, Reads::Field)
    }

    // A field that a note of a function reads, through the fields that come
    // before it in the note: w->regions.capacity, m->plan->rows. A field
    // that is a struct is that struct. One that is a pointer to a struct is
    // read, and the note says by it that the pointer is not NULL, as it
    // says of a parameter whose field it names.
    fn read_path(&mut self, root: &str, structure: &str, path: &[String]) -> Result<String> {
        let (last, steps) = path.split_last().context("a note names no field")?;
        let mut base = root.to_owned();
        let mut structure = structure.to_owned();
        for name in steps {
            let (i, (_, ty)) = self
                .module
                .info
                .fields(&structure)
                .iter()
                .enumerate()
                .find(|(_, f)| f.0 == name)
                .with_context(|| format!("unknown field {structure}.{name}"))?;
            let composite = ty.composite;
            let pointee = ty.structure.clone();
            let kind = self.member(&structure, i)?;
            let address = self.emit(format!(
                "getelementptr %{structure}, ptr {base}, i32 0, i32 {i}"
            ));
            let inner = kind
                .strip_prefix('%')
                .filter(|k| k.trim_start_matches('"').starts_with("struct."));
            let (to, next) = if let Some(inner) = inner {
                (address, inner.to_owned())
            } else if kind == "ptr" && composite {
                self.noted(&base, &structure, i, &address);
                (self.emit(format!("load ptr, ptr {address}")), pointee)
            } else {
                bail!("a note goes through {name}, which is not a struct or a pointer to one")
            };
            self.step(&base, &structure, i, inner.is_none(), &to);
            (base, structure) = (to, next);
        }
        self.read_member(&base, &structure, last, Reads::Function)
    }

    fn read_member(
        &mut self,
        base: &str,
        structure: &str,
        name: &str,
        how: Reads,
    ) -> Result<String> {
        let optional = how == Reads::Optional;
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
        ensure!(
            whole(kind),
            "a note reads {name} of {}, which is neither a whole number nor a pointer",
            tag(structure)
        );
        let mut address = self.emit(format!(
            "getelementptr %{structure}, ptr {base}, i32 0, i32 {i}"
        ));
        if optional {
            let null = self.emit(format!("icmp eq ptr {base}, null"));
            address = self.emit(format!("select i1 {null}, ptr @rws.absent, ptr {address}"));
        }
        let value = self.emit(format!("load {kind}, ptr {address}"));
        if !optional {
            self.noted(base, structure, i, &address);
            // What the field's own notes say holds of what a function's
            // note reads, as of what the code reads (load() in fields.rs).
            // Not in a local struct, where those notes hold only once the
            // fields that they name are set.
            let limited = how == Reads::Function
                && !self.own(base)
                && rx!(r"^i\d+$").is_match(kind)
                && self
                    .field_notes(structure, name)
                    .iter()
                    .any(|s| s.starts_with("most:") || s.starts_with("where:"));
            if limited {
                let wide = self.wide(kind, &value, false);
                self.limits(base, structure, name, wide)?;
            }
        }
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

    fn names_result(&self, scope: Lookup, name: &str) -> bool {
        name == "result"
            && match scope {
                Lookup::Parameters => !self.names.values().any(|p| p.0 == name),
                Lookup::Call(sig, _) => !sig.params.iter().any(|p| p.0 == name),
                _ => false,
            }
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
        if self.names_result(scope, name) {
            ensure!(path.len() <= 2, "a note goes through more than one struct");
            if path.len() == 1 {
                let (kind, value, signed) = self
                    .returned
                    .clone()
                    .context("a note names result where nothing is returned")?;
                ensure!(
                    whole(&kind),
                    "a note names result, which is neither a whole number nor a pointer"
                );
                return Ok(self.wide(&kind, &value, signed));
            }
            let (ptr, structure, optional) = self
                .result
                .clone()
                .context("a note names result where no pointer to a struct is returned")?;
            let how = if optional {
                Reads::Optional
            } else {
                Reads::Field
            };
            return self.read_member(&ptr, &structure, &path[1], how);
        }
        match scope {
            Lookup::Constant => bail!("the bound on an array field must be constant"),
            Lookup::Parameters => {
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
                    ensure!(
                        whole(kind),
                        "a note names {name}, which is neither a whole number nor a pointer"
                    );
                    Ok(self.wide(kind, r, ty.signed))
                } else {
                    // What a note reads in the first block is read on every
                    // way to a call after it, as what the code reads there
                    // is (access() in pointers.rs).
                    if self.block.is_empty() {
                        self.accessed.insert(self.same(r));
                    }
                    self.read_path(r, &ty.structure, &path[1..])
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
                    ensure!(
                        whole(first_type(arg)),
                        "a note names {name}, which is neither a whole number nor a pointer"
                    );
                    Ok(self.wide(first_type(arg), value, ty.signed))
                } else {
                    self.read_path(value, &ty.structure, &path[1..])
                }
            }
            Lookup::Field {
                base,
                structure,
                field,
                change,
            } => {
                ensure!(
                    path.len() == 1,
                    "a note of a field names a field of another struct"
                );
                if let Some((kind, value)) = change.filter(|_| field == name) {
                    ensure!(
                        whole(kind),
                        "a note names {name}, which is neither a whole number nor a pointer"
                    );
                    return Ok(self.wide(kind, value, false));
                }
                self.read_field(base, structure, name)
            }
        }
    }

    // The number that a note gives. With 'there', it is taken not to wrap.
    pub(super) fn expression(&mut self, text: &str, scope: Lookup, there: bool) -> Result<String> {
        let expr =
            expression::parse(text).with_context(|| format!("cannot read the note '{text}'"))?;
        self.number(&expr, scope, there)
            .with_context(|| format!("cannot read the note '{text}'"))
    }

    // Whether what a note claims is so.
    pub(super) fn condition(&mut self, text: &str, scope: Lookup, there: bool) -> Result<String> {
        let expr =
            expression::parse(text).with_context(|| format!("cannot read the note '{text}'"))?;
        self.truth(&expr, scope, there)
            .with_context(|| format!("cannot read the note '{text}'"))
    }

    // What a note comes to where it is checked, and whether its arithmetic
    // wrapped on the way. Where a note is taken as given, its arithmetic is
    // taken not to wrap, so a check has to show that of the same numbers.
    pub(super) fn checked_expression(
        &mut self,
        text: &str,
        scope: Lookup,
    ) -> Result<(String, Option<String>)> {
        self.watched(|s| s.expression(text, scope, false))
    }

    // What a note comes to where it is taken as given, and whether its
    // arithmetic wrapped, for exact() to say that it did not: a flag on the
    // arithmetic alone tells clang nothing that a later check can use.
    pub(super) fn given_expression(
        &mut self,
        text: &str,
        scope: Lookup,
    ) -> Result<(String, Option<String>)> {
        self.watched(|s| s.expression(text, scope, true))
    }

    pub(super) fn given_condition(
        &mut self,
        text: &str,
        scope: Lookup,
    ) -> Result<(String, Option<String>)> {
        self.watched(|s| s.condition(text, scope, true))
    }

    // A note that was checked had arithmetic that did not wrap, but where
    // the check let it pass for another reason, such as a pointer being NULL.
    pub(super) fn exact(&mut self, wrapped: Option<String>, unless: Option<&str>) {
        let Some(wrapped) = wrapped else {
            return;
        };
        let mut ok = self.emit(format!("xor i1 {wrapped}, true"));
        if let Some(unless) = unless {
            ok = self.emit(format!("select i1 {unless}, i1 true, i1 {ok}"));
        }
        self.assume(ok);
    }

    fn watched(
        &mut self,
        emit: impl FnOnce(&mut Self) -> Result<String>,
    ) -> Result<(String, Option<String>)> {
        let before = self.wraps.replace(vec![]);
        let positive = std::mem::replace(&mut self.positive, true);
        let value = emit(self);
        self.positive = positive;
        let wraps = std::mem::replace(&mut self.wraps, before).unwrap_or_default();
        let mut wrapped: Option<String> = None;
        for next in wraps {
            wrapped = Some(match wrapped {
                Some(any) => self.emit(format!("or i1 {any}, {next}")),
                None => next,
            });
        }
        Ok((value?, wrapped))
    }

    // As many elements as a checked note says, and more than anything has
    // where its arithmetic wrapped.
    pub(super) fn checked_size(&mut self, text: &str, scope: Lookup) -> Result<String> {
        let (n, wrapped) = self.checked_expression(text, scope)?;
        Ok(match wrapped {
            Some(wrapped) => self.emit(format!("select i1 {wrapped}, i64 -1, i64 {n}")),
            None => n,
        })
    }

    // Whether what a checked note claims is so, with arithmetic that did not wrap.
    pub(super) fn checked_condition(&mut self, text: &str, scope: Lookup) -> Result<String> {
        let before = self.wraps.replace(vec![]);
        let ok = self.condition(text, scope, false);
        let wraps = std::mem::replace(&mut self.wraps, before).unwrap_or_default();
        let mut ok = ok?;
        for wrapped in wraps {
            ok = self.unless(Some(&wrapped), ok);
        }
        Ok(ok)
    }

    // What wrapped since 'from' counts only where 'which' is as 'chosen'
    // says, as only there does a note come to that arithmetic.
    fn only(&mut self, from: usize, which: &str, chosen: bool) {
        let Some(wraps) = &self.wraps else {
            return;
        };
        for i in from..wraps.len() {
            let wrapped = self.wraps.as_ref().unwrap()[i].clone();
            let guarded = self.emit(if chosen {
                format!("select i1 {which}, i1 {wrapped}, i1 false")
            } else {
                format!("select i1 {which}, i1 false, i1 {wrapped}")
            });
            self.wraps.as_mut().unwrap()[i] = guarded;
        }
    }

    pub(super) fn unless(&mut self, wrapped: Option<&str>, ok: String) -> String {
        match wrapped {
            // A select, as the claim may be of a number that wrapped.
            Some(wrapped) => self.emit(format!("select i1 {wrapped}, i1 false, i1 {ok}")),
            None => ok,
        }
    }

    // Whether a sum, product or shift of a note came to more than 64 bits hold.
    fn wrapped(&mut self, op: &str, a: &str, b: &str, value: &str) -> Option<String> {
        let (x, constant) = match (a.parse::<u64>(), b.parse::<u64>()) {
            (_, Ok(c)) => (a, Some(c)),
            (Ok(c), _) if op != "shl" => (b, Some(c)),
            _ => (a, None),
        };
        Some(match (op, constant) {
            ("add", Some(c)) => self.emit(format!("icmp ugt i64 {x}, {}", u64::MAX - c)),
            ("add", None) => self.emit(format!("icmp ult i64 {value}, {a}")),
            ("mul", Some(0)) => return None,
            ("mul", Some(c)) => self.emit(format!("icmp ugt i64 {x}, {}", u64::MAX / c)),
            ("mul", None) => {
                let zero = self.emit(format!("icmp eq i64 {b}, 0"));
                let by = self.emit(format!("select i1 {zero}, i64 1, i64 {b}"));
                let most = self.emit(format!("udiv i64 -1, {by}"));
                self.emit(format!("icmp ugt i64 {a}, {most}"))
            }
            ("shl", Some(c)) if c < 64 => self.emit(format!("icmp ugt i64 {x}, {}", u64::MAX >> c)),
            ("shl", Some(_)) => "true".into(),
            ("shl", None) => {
                let back = self.emit(format!("lshr i64 {value}, {b}"));
                let lost = self.emit(format!("icmp ne i64 {back}, {a}"));
                let far = self.emit(format!("icmp ugt i64 {b}, 63"));
                self.emit(format!("select i1 {far}, i1 true, i1 {lost}"))
            }
            _ => return None,
        })
    }

    fn number(&mut self, expr: &Expr, scope: Lookup, there: bool) -> Result<String> {
        let positive = self.positive;
        self.positive = positive && !expr.truth();
        let value = self.emit_expr(expr, scope, there);
        self.positive = positive;
        let value = value?;
        Ok(if expr.truth() {
            self.wide("i1", &value, false)
        } else {
            value
        })
    }

    fn truth(&mut self, expr: &Expr, scope: Lookup, there: bool) -> Result<String> {
        let value = self.emit_expr(expr, scope, there)?;
        Ok(if expr.truth() {
            value
        } else if value.parse::<num_bigint::BigInt>().is_ok() {
            (value != "0").to_string()
        } else {
            self.emit(format!("icmp ne i64 {value}, 0"))
        })
    }

    fn emit_expr(&mut self, expr: &Expr, scope: Lookup, there: bool) -> Result<String> {
        match expr {
            Expr::Number(n) => Ok(n.clone()),
            Expr::Name(path) => self.lookup(scope, path),
            Expr::Size(name) => {
                let kind = format!("%struct.{name}");
                ensure!(
                    self.module.bodies.contains_key(kind.as_str()),
                    "sizeof({name}), which is not a struct that this source uses"
                );
                Ok(Self::bytes(&kind))
            }
            Expr::Call(name, of) => self.vector(name, of, scope),
            Expr::Index(..) => bail!("an element of an array, where only a size can name one"),
            Expr::Not(x) => {
                let positive = std::mem::replace(&mut self.positive, false);
                let x = self.truth(x, scope, there);
                self.positive = positive;
                let x = x?;
                Ok(self.emit(format!("xor i1 {x}, true")))
            }
            Expr::Choice(which, x, y) => {
                let positive = std::mem::replace(&mut self.positive, false);
                let which = self.truth(which, scope, there);
                self.positive = positive;
                let which = which?;
                let kind = if expr.truth() { "i1" } else { "i64" };
                let arm = |s: &mut Self, of: &Expr, chosen: bool| -> Result<String> {
                    let from = s.wraps.as_ref().map_or(0, Vec::len);
                    let value = if kind == "i1" {
                        s.truth(of, scope, there)?
                    } else {
                        s.number(of, scope, there)?
                    };
                    s.only(from, &which, chosen);
                    Ok(value)
                };
                let x = arm(self, x, true)?;
                let y = arm(self, y, false)?;
                Ok(self.emit(format!("select i1 {which}, {kind} {x}, {kind} {y}")))
            }
            Expr::Binary(op, x, y) => {
                if matches!(*op, "and" | "or") {
                    let a = self.truth(x, scope, there)?;
                    let from = self.wraps.as_ref().map_or(0, Vec::len);
                    let b = self.truth(y, scope, there)?;
                    // As C has it, the right side counts only where the left
                    // does not settle it. Where this part makes the note so
                    // by being so, a right side that wrapped is one that is
                    // not so, which is plainer for clang than a test apart.
                    let after = self.wraps.as_ref().map_or(0, Vec::len);
                    if self.positive && after > from {
                        let wraps = self.wraps.as_mut().unwrap().split_off(from);
                        let mut b = b;
                        for wrapped in wraps {
                            b = self.emit(format!("select i1 {wrapped}, i1 false, i1 {b}"));
                        }
                        return Ok(self.emit(format!("{op} i1 {a}, {b}")));
                    }
                    self.only(from, &a, *op == "and");
                    if !there || !y.wraps() {
                        return Ok(self.emit(format!("{op} i1 {a}, {b}")));
                    }
                    // A select, as arithmetic that is taken not to wrap is
                    // poison where it does.
                    return Ok(self.emit(if *op == "and" {
                        format!("select i1 {a}, i1 {b}, i1 false")
                    } else {
                        format!("select i1 {a}, i1 true, i1 {b}")
                    }));
                }
                let a = self.number(x, scope, there)?;
                let b = self.number(y, scope, there)?;
                Ok(match *op {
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
                        let b = if !matches!(*op, "udiv" | "urem") {
                            b
                        } else if b == "0" {
                            "1".into()
                        } else if b.parse::<u128>().is_err() {
                            let zero = self.emit(format!("icmp eq i64 {b}, 0"));
                            self.emit(format!("select i1 {zero}, i64 1, i64 {b}"))
                        } else {
                            b
                        };
                        let op = if *op == "bitand" { "and" } else { op };
                        let value = self.emit(format!("{op}{flags} i64 {a}, {b}"));
                        // x * (n / x) is at most n.
                        let quotient = |of: &Expr, by: &Expr| matches!(of, Expr::Binary("udiv", _, d) if **d == *by);
                        let whole = op == "mul" && (quotient(x, y) || quotient(y, x));
                        if self.wraps.is_some() && !whole {
                            if let Some(wrapped) = self.wrapped(op, &a, &b, &value) {
                                self.wraps.as_mut().unwrap().push(wrapped);
                            }
                        }
                        value
                    }
                })
            }
        }
    }

    // What R says of a vector that a note names: how long it is.
    // It is the number that the function itself gets from the call, so
    // that what a caller reads from the same vector is the same.
    fn vector(&mut self, name: &str, of: &Expr, scope: Lookup) -> Result<String> {
        ensure!(
            matches!(
                name,
                "XLENGTH" | "LENGTH" | "Rf_xlength" | "Rf_length" | "TYPEOF"
            ),
            "{name}(), which a note cannot call"
        );
        let Expr::Name(path) = of else {
            bail!("{name}() of what is not a name");
        };
        let ptr = match scope {
            _ if path.len() == 1 && self.names_result(scope, &path[0]) => {
                let (kind, value, _) = self
                    .returned
                    .as_ref()
                    .context("a note names result where nothing is returned")?;
                ensure!(kind == "ptr", "{name}() of what is not a vector");
                value.clone()
            }
            Lookup::Parameters if path.len() == 1 => {
                let (&r, _) = self
                    .names
                    .iter()
                    .find(|(_, p)| p.0 == path[0])
                    .with_context(|| format!("unknown parameter {}", path[0]))?;
                let kind = self
                    .params
                    .iter()
                    .find(|p| last(p) == r)
                    .map(|p| first_type(p));
                ensure!(kind == Some("ptr"), "{name}() of what is not a vector");
                r.to_owned()
            }
            Lookup::Call(sig, args) if path.len() == 1 => {
                let (_, i) = calls::position(sig, &path[0], args.len())?;
                ensure!(
                    first_type(args[i]) == "ptr",
                    "{name}() of what is not a vector"
                );
                calls::argument_value(args[i]).to_owned()
            }
            _ => {
                let at = self.lookup(scope, path)?;
                self.emit(format!("inttoptr i64 {at} to ptr"))
            }
        };
        if name == "TYPEOF" {
            let kind = self.kind(&format!("ptr {ptr}"));
            return Ok(self.emit(format!("zext i32 {kind} to i64")));
        }
        Ok(self.length(&format!("ptr {ptr}")))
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
                let (mut n, wrapped) = self.given_expression(text, scope)?;
                let mut none = self.emit(format!("icmp eq ptr {r}, null"));
                if let Lookup::Field { base, field, .. } = scope {
                    if let Some(local) = self.local(base) {
                        let unset = self.unset(&local, text, field, "");
                        n = self.emit(format!("select i1 {unset}, i64 0, i64 {n}"));
                        none = self.emit(format!("select i1 {unset}, i1 true, i1 {none}"));
                    }
                }
                self.exact(wrapped, Some(&none));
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
        self.find_accesses();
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
            let mut at = if let Some(c) = rx!(r"\b(?:sret|byval)\((.+?)\)(?: |$)").captures(param) {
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
            let prefix = format!("prefix:{name}=");
            for note in notes {
                if let Some(bytes) = note.strip_prefix(&prefix) {
                    // An allocation header precedes the supplied payload.
                    // Moving its base back must not increase room ahead of it.
                    ensure!(at[0] == "0", "a prefix requires a pointer at offset zero");
                    let n = self.expression(bytes, Lookup::Constant, true)?;
                    ensure!(
                        n.starts_with('%') || n.parse::<u64>().is_ok_and(|v| v <= MOST),
                        "the prefix exceeds the maximum object size"
                    );
                    self.at_most(&n, MOST);
                    self.at_most(&at[1], MOST);
                    let extent = self.emit(format!("add nuw i64 {n}, {}", at[1]));
                    at = [n, extent];
                }
            }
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
                let (cond, wrapped) = self.given_condition(text, Lookup::Parameters)?;
                self.assume(cond);
                self.exact(wrapped, None);
            }
        }
        Ok(())
    }

    // Whether what is returned is true, as C has it: not zero, and not NULL.
    pub(super) fn nonzero(&mut self, kind: &str, value: &str) -> Result<String> {
        ensure!(
            whole(kind) && !value.is_empty(),
            "RWS_ENSURES_IF_TRUE() of what returns neither a number nor a pointer"
        );
        Ok(match kind {
            "i1" => value.to_owned(),
            "ptr" => self.emit(format!("icmp ne ptr {value}, null")),
            _ => self.emit(format!("icmp ne {kind} {value}, 0")),
        })
    }

    // Whether a claim names a field of the result: it then also says that
    // there is a result, and cannot name the result by itself as well.
    pub(super) fn of_result(text: &str) -> Result<bool> {
        let expr =
            expression::parse(text).with_context(|| format!("cannot read the note '{text}'"))?;
        let mut names = vec![];
        expr.names(&mut names);
        let results = || names.iter().filter(|path| path[0] == "result");
        let field = results().any(|path| path.len() > 1);
        ensure!(
            !field || results().all(|path| path.len() > 1),
            "the note '{text}' names result and a field of it: the second says that there is a result"
        );
        Ok(field)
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
    fn returned_struct(&self, rest: &str) -> Option<(String, String, bool)> {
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
            if kind == "given" {
                let (&given, _) = self
                    .names
                    .iter()
                    .find(|(_, p)| p.0 == text)
                    .with_context(|| format!("unknown parameter {text}"))?;
                let ptr = rest
                    .strip_prefix("ptr ")
                    .context("expected pointer return")?;
                let same = self.emit(format!("icmp eq ptr {ptr}, {given}"));
                self.claim(
                    &same,
                    &format!("returns what is not '{text}', and so reaches"),
                );
                continue;
            }
            if !matches!(kind, "returns" | "iftrue" | "ensures") {
                continue;
            }
            let of = kind != "returns" && Self::of_result(text)?;
            self.result = self.returned_struct(rest).filter(|_| of);
            self.returned = (rest != "void").then(|| {
                let signed = self.signature(self.name).is_some_and(|s| s.result.signed);
                (first_type(rest).to_owned(), last(rest).to_owned(), signed)
            });
            let said = if kind == "returns" {
                self.checked_size(text, Lookup::Parameters)
            } else {
                self.checked_condition(text, Lookup::Parameters)
            };
            let result = self.result.take();
            self.returned = None;
            let mut said = said?;
            // A note on a field of the result says that there is a result.
            if let Some((ptr, _, _)) = result.filter(|_| of) {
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
                    let so = self.nonzero(first_type(rest), last(rest))?;
                    said = self.emit(format!("select i1 {so}, i1 {said}, i1 true"));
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
