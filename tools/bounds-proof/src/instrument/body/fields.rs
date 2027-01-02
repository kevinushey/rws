//! Check loads and stores, including relationships between two fields
//! and the element-wise limits on local arrays.
use super::*;
use notes::Lookup;

fn field(rest: &str) -> Option<(&str, &str, usize)> {
    let (_, [structure, base, index]) =
        rx!(r#"^inbounds (?:nuw )?%([-\w."]+), ptr (%[-\w.]+), i32 0, i32 (\d+)"#)
            .captures(rest)?
            .extract();
    Some((base, structure, index.parse().ok()?))
}

impl Body<'_> {
    pub(super) fn field_of(&self, address: &str) -> Option<(String, String, usize)> {
        let mut ptr = address;
        loop {
            let (op, rest) = self.def(ptr);
            if op == "call" && rest.contains("@llvm.ptr.annotation") {
                ptr = rx!(r"\(ptr (%[-\w.]+)").captures(rest)?.get(1)?.as_str();
                continue;
            }
            if op == "getelementptr" {
                let (base, structure, index) = field(rest)?;
                return Some((base.into(), structure.into(), index));
            }
            break;
        }
        None
    }

    // A count can be bounded by another count, itself bounded by the
    // capacity. Follow those fields on a load, never while checking a
    // proposed assignment. A cycle adds no further facts.
    pub(super) fn limits(
        &mut self,
        base: &str,
        structure: &str,
        field: &str,
        value: String,
    ) -> Result<()> {
        let mut todo = vec![(field, value)];
        let mut seen = Set::default();
        let local = self.local(base);
        while let Some((field, value)) = todo.pop() {
            if !seen.insert(field) {
                continue;
            }
            for note in self.field_notes(structure, field) {
                let scope = Lookup::Field {
                    base,
                    structure,
                    field,
                    change: Some(("i64", &value)),
                };
                if let Some(text) = note.strip_prefix("where:") {
                    let mut holds = self.condition(text, scope, false)?;
                    if let Some(local) = &local {
                        let unset = self.unset(local, text, field, "");
                        holds = self.emit(format!("or i1 {unset}, {holds}"));
                    }
                    self.assume(holds);
                    continue;
                }
                let Some(text) = note.strip_prefix("most:") else {
                    continue;
                };
                let most = self.expression(text, scope, true)?;
                let mut ok = self.emit(format!("icmp ule i64 {value}, {most}"));
                if let Some(local) = &local {
                    let unset = self.unset(local, text, field, "");
                    ok = self.emit(format!("or i1 {unset}, {ok}"));
                }
                self.assume(ok);
                if !self.field_notes(structure, text).is_empty() {
                    todo.push((text, most));
                }
            }
        }
        Ok(())
    }

    pub(super) fn load(&mut self, line: &str, r: &str, rest: &str) -> Result<()> {
        let (_, [kind, address]) =
            rx!(r"^(?:volatile |atomic )*([\[{<].*?[\]}>]|\S+), ptr (.+?)(?:, align.*)?$")
                .captures(rest)
                .context("unsupported load")?
                .extract();
        self.access(address, kind, "reads");
        if kind.starts_with(['[', '{', '<', '%']) {
            self.copied_out(address);
        }
        self.out.push(line.into());
        if kind != "ptr" {
            if rx!(r"^i\d+$").is_match(kind) {
                if let Some((base, structure, i)) = self.field_of(address) {
                    if rest.starts_with("i64, ") {
                        if let Some(before) =
                            self.lengths.get(&(self.same(&base), structure.clone(), i))
                        {
                            *self.out.last_mut().unwrap() = format!("  {r} = add i64 {before}, 0");
                        }
                    }
                    if let Some(&(field, _)) = self.module.info.fields(&structure).get(i) {
                        if self
                            .field_notes(&structure, field)
                            .iter()
                            .any(|s| s.starts_with("most:") || s.starts_with("where:"))
                        {
                            let value = self.wide(kind, r, false);
                            self.limits(&base, &structure, field, value)?;
                        }
                    }
                }
            }
            self.read_element(address, kind, r);
            return Ok(());
        }
        self.load_elements(address, r);
        self.held_elements(address, r)?;
        if self.kept(address) {
            let at = ["o", "n"].map(|part| {
                let slot = self.keeps(address, part);
                self.emit(format!("load i64, ptr {slot}"))
            });
            self.size.insert(r.into(), at);
            return Ok(());
        }
        // Clang can spell a constant GEP as a byte offset instead of
        // a member index. Use the layout, including any padding.
        let mut field = None;
        for operand in [address, self.def(address).1] {
            if let Some(c) = rx!(r"@rws_r, i32 0, i32 (\d+)").captures(operand) {
                field = self
                    .module
                    .info
                    .fields("struct.rws_runtime")
                    .get(c[1].parse::<usize>()?)
                    .map(|f| f.0);
            } else if let Some(c) = rx!(r"i8, ptr @rws_r, i64 (\d+)(?:\)|$)").captures(operand) {
                field = self
                    .module
                    .info
                    .runtime_offsets
                    .get(&c[1].parse::<usize>()?)
                    .copied();
            }
            if field.is_some() {
                break;
            }
        }
        if let Some(field) = field {
            self.runtime
                .insert(r.into(), field.trim_start_matches("r_").into());
            // The table is filled by offset, where no store names a field:
            // what a note says of one of its pointers is taken as given.
            let structure = "struct.rws_runtime";
            let notes = self.field_notes(structure, field);
            let listed = self.module.info.fields(structure);
            if let Some((_, ty)) = listed.iter().find(|f| f.0 == field) {
                if notes.iter().any(|n| n.starts_with("has:")) {
                    let scope = Lookup::Field {
                        base: "@rws_r",
                        structure,
                        field,
                        change: None,
                    };
                    let at = self.sized(r, notes.iter().map(String::as_str), ty, scope)?;
                    self.size.insert(r.into(), at);
                }
            }
            return Ok(());
        }
        if let Some((base, structure, i)) = self.field_of(address) {
            if let Some((field, ty)) = self.module.info.fields(&structure).get(i) {
                let scope = Lookup::Field {
                    base: &base,
                    structure: &structure,
                    field,
                    change: None,
                };
                let notes = self.field_notes(&structure, field);
                let at = self.sized(r, notes.iter().map(String::as_str), ty, scope)?;
                self.size.insert(r.into(), at);
                return Ok(());
            }
        }
        let at = range(self.unknown());
        self.size.insert(r.into(), at);
        Ok(())
    }

    pub(super) fn store(&mut self, line: &str, rest: &str) -> Result<()> {
        let (kind, value, address) = pointers::store_parts(rest)?;
        self.access(address, kind, "writes");
        self.write_element(address, kind, value);
        if let Some((base, structure, index)) = self.field_of(address) {
            self.set_field(kind, value, &base, &structure, index)?;
            if self.local(&base).is_none() {
                self.written(&base);
            }
        } else if let Some(local) = self.root(&self.same(address)).and_then(|r| self.local(r)) {
            // a struct that a call returns by value is stored as a whole
            self.written(&local);
        }
        self.out.push(match self.steady.get(value) {
            Some(copy) => {
                line.replacen(&format!("ptr {value}, ptr"), &format!("ptr {copy}, ptr"), 1)
            }
            None => line.to_owned(),
        });
        if kind == "ptr" && self.kept(address) {
            for (part, n) in ["o", "n"].into_iter().zip(self.bounds(value)) {
                let slot = self.keeps(address, part);
                self.out.push(format!("  store i64 {n}, ptr {slot}"));
            }
        }
        Ok(())
    }

    // Paired writes count only if they refer to the same object within
    // this block. A write to the same field of a different object cannot
    // discharge the obligation. Nor can one that comes after something
    // that may go by the notes while the two fields disagree: a read of
    // the field that has the note, or a call that can read the struct.
    fn later(&self, base: &str, structure: &str, field: &str, noted: &str) -> bool {
        let base = self.same(base);
        let of_base = |r: &str| {
            self.same(r) == base
                || self
                    .field_of(r)
                    .is_some_and(|(object, _, _)| self.same(&object) == base)
        };
        let fields = self.module.info.fields(structure);
        let Some(member) = fields.iter().position(|f| f.0 == noted) else {
            return false;
        };
        for (index, line) in self.lines.iter().enumerate().skip(self.index + 1) {
            if label(line).is_some() {
                break;
            }
            match parts(line) {
                Some((_, "call", rest)) => {
                    let note =
                        rx!(r"@(?:llvm\.|rws_(?:trusted_)?bound\(|rws_room\()").is_match(rest);
                    let handed = rx!(r"ptr (?:[a-z]+(?:\([^)]*\))? )*(%[-\w.]+)")
                        .captures_iter(rest)
                        .any(|c| of_base(&c[1]));
                    if rest.contains("@llvm.mem")
                        || !note
                            && (handed
                                || self.lib.reads(
                                    &self.module.key(self.name),
                                    index,
                                    structure,
                                    member,
                                ))
                    {
                        break;
                    }
                }
                Some((_, "load", rest)) => {
                    let read = rx!(r", ptr (%[-\w.]+)")
                        .captures(rest)
                        .and_then(|c| self.field_of(&c[1]));
                    if read.is_some_and(|(object, ty, i)| {
                        ty == structure && self.same(&object) == base && i == member
                    }) {
                        break;
                    }
                }
                _ => (),
            }
            if let Some(c) = rx!(r"^\s+store .*, ptr (%[-\w.]+)").captures(line) {
                if let Some((object, ty, index)) = self.field_of(&c[1]) {
                    if ty == structure
                        && self.same(&object) == base
                        && self
                            .module
                            .info
                            .fields(&ty)
                            .get(index)
                            .is_some_and(|f| f.0 == field)
                    {
                        return true;
                    }
                }
            }
        }
        false
    }

    // A positional initializer such as { data, size } stores the pointer
    // before its length. Defer its check to the very next store, only
    // allowing address calculations and loads of local scalars in between.
    // A tag can follow other fields of that same initializer, but
    // an intervening call or read of a member can observe the object.
    fn next_store(&self, base: &str, structure: &str, field: &str, tag: bool) -> Option<usize> {
        for (index, line) in self.lines.iter().enumerate().skip(self.index + 1) {
            let (_, op, rest) = parts(line)?;
            match op {
                "getelementptr" => continue,
                "call" if tag && rest.contains("@llvm.ptr.annotation") => continue,
                "load" => {
                    let ptr = rx!(r", ptr (%[-\w.]+)").captures(rest)?;
                    if self.def(&ptr[1]).0 != "alloca" {
                        return None;
                    }
                }
                "store" => {
                    let rest = clean(rest);
                    let (_, _, address) = pointers::store_parts(&rest).ok()?;
                    let (object, ty, i) = self.field_of(address)?;
                    // Consecutive assignments can each reload the struct
                    // pointer from the same single-assignment local.
                    if ty != structure || self.same(&object) != self.same(base) {
                        return None;
                    }
                    if self.module.info.fields(&ty).get(i)?.0 == field {
                        return Some(index);
                    }
                    if !tag {
                        return None;
                    }
                }
                _ => return None,
            }
        }
        None
    }

    fn check_pointer(
        &mut self,
        field: &str,
        ptr: &str,
        n: String,
        ty: &Type,
        unset: Option<String>,
    ) -> Result<()> {
        let width = ty.bytes.context("has requires a pointer")?;
        let mut null = self.emit(format!("icmp eq ptr {ptr}, null"));
        if let Some(unset) = unset {
            null = self.emit(format!("or i1 {null}, {unset}"));
        }
        self.trace_pointer(ptr);
        let at = self.bounds(ptr);
        let need = self.emit(format!("select i1 {null}, i64 0, i64 {n}"));
        self.test_elements(
            at,
            &need,
            width,
            &format!("sets {field} to less than its note says, or"),
            None,
        );
        Ok(())
    }

    fn set_field(
        &mut self,
        kind: &str,
        value: &str,
        base: &str,
        structure: &str,
        index: usize,
    ) -> Result<()> {
        let listed = self.module.info.fields(structure);
        let Some((field, ty)) = listed.get(index) else {
            return Ok(());
        };
        let field = *field;
        let read = Lookup::Field {
            base,
            structure,
            field,
            change: None,
        };
        let changed = Lookup::Field {
            base,
            structure,
            field,
            change: Some((kind, value)),
        };
        let object = self.same(base);
        let local = self.local(base);
        for note in self.field_notes(structure, field) {
            let (what, text) = note.split_once(':').unwrap_or((note, ""));
            match what {
                "fixed" if self.root(base).is_none() && self.return_storage != Some(&object) => {
                    let unset = if self.initializes.contains(&(object.clone(), field.into())) {
                        let old = self.read_field(base, structure, field)?;
                        self.emit(format!("icmp eq i64 {old}, 0"))
                    } else {
                        "false".into()
                    };
                    self.claim(
                        &unset,
                        &format!("changes {field}, which is fixed, and so reaches"),
                    );
                }
                "most" => {
                    let (most, wrapped) = self.checked_expression(text, read)?;
                    let n = self.wide(kind, value, false);
                    let ok = self.emit(format!("icmp ule i64 {n}, {most}"));
                    let mut ok = self.unless(wrapped.as_deref(), ok);
                    if let Some(local) = &local {
                        let unset = self.unset(local, text, "", field);
                        ok = self.emit(format!("or i1 {unset}, {ok}"));
                    }
                    self.claim(
                        &ok,
                        &format!("sets {field} to more than its note says, and so reaches"),
                    );
                }
                "has" if value != "null" => {
                    if let Some(i) = self.next_store(base, structure, text, false) {
                        self.paired = Some((i, field.into(), value.into()));
                    } else {
                        let n = self.checked_size(text, read)?;
                        let unset = local.as_ref().map(|l| self.unset(l, text, "", field));
                        self.check_pointer(field, value, n, ty, unset)?;
                    }
                }
                "elements" if kind == "ptr" && self.member(structure, index)? == "ptr" => {
                    self.hold(base, structure, field, value)?;
                }
                "until" => {
                    let at = self.bounds(value);
                    self.started.insert(
                        (object.clone(), structure.into(), text.into()),
                        (at, value.into()),
                    );
                    if !self.later(base, structure, text, field) {
                        let at = self.bounds(value);
                        self.test(at, "0", &format!("moves {field} past its end, to"), None);
                    }
                }
                _ => (),
            }
        }
        for (at, (other, other_ty)) in listed.iter().enumerate() {
            let other = *other;
            for note in self.field_notes(structure, other) {
                let Some((what, text)) = note.split_once(':') else {
                    continue;
                };
                let mentions = || rx!(r"\w+").find_iter(text).any(|m| m.as_str() == field);
                match what {
                    "ids" if text.split_once('=').is_some_and(|(b, _)| b == field) => {
                        ensure!(ty.unsigned && kind == "i32", "expected a uint32_t ID base");
                        self.change_base(base, structure, other, text, value)?;
                    }
                    "elements"
                        if other != field && mentions() && self.member(structure, at)? == "ptr" =>
                    {
                        self.raise(base, structure, other, (field, kind, value), local.as_ref())?;
                    }
                    "where"
                        if other == field
                            || mentions()
                                && self.next_store(base, structure, other, true).is_none() =>
                    {
                        let mut ok = self.condition(text, changed, false)?;
                        if let Some(local) = &local {
                            let unset = self.unset(local, text, other, field);
                            ok = self.emit(format!("or i1 {unset}, {ok}"));
                        }
                        self.claim(
                            &ok,
                            &format!(
                                "sets {field} contrary to the note on {other}, and so reaches"
                            ),
                        );
                    }
                    "has"
                        if text == field
                            && self
                                .paired
                                .as_ref()
                                .is_some_and(|(i, name, _)| *i == self.index && other == name) =>
                    {
                        let (_, _, ptr) = self.paired.take().unwrap();
                        let n = self.wide(kind, value, false);
                        self.check_pointer(other, &ptr, n, other_ty, None)?;
                    }
                    "has" if mentions() && !self.later(base, structure, other, other) => {
                        let old = self.expression(text, read, true)?;
                        let new = self.checked_size(text, changed)?;
                        let addr = self.read_field(base, structure, other)?;
                        let empty = self.emit(format!("icmp eq i64 {addr}, 0"));
                        let fits = self.emit(format!("icmp ule i64 {new}, {old}"));
                        let ok = self.emit(format!("select i1 {empty}, i1 true, i1 {fits}"));
                        let what =
                            format!("says that {other} has more than it had, and so reaches");
                        if let Some(local) = &local {
                            // The pointer stored here a moment ago may have the room,
                            // where the count that was there before says nothing.
                            let unset = self.unset(local, text, other, field);
                            let skip = self.emit(format!("or i1 {ok}, {unset}"));
                            let need = self.emit(format!("select i1 {skip}, i64 0, i64 {new}"));
                            let room = self.kept_room(local, at);
                            let width = other_ty.bytes.context("has requires a pointer")?;
                            self.test_elements(room, &need, width, &what, None);
                        } else {
                            self.claim(&ok, &what);
                        }
                    }
                    "most"
                        if other != field
                            && mentions()
                            && !self.later(base, structure, other, other) =>
                    {
                        let (n, wrapped) = self.checked_expression(text, changed)?;
                        let x = self.read_field(base, structure, other)?;
                        let ok = self.emit(format!("icmp ule i64 {x}, {n}"));
                        let mut ok = self.unless(wrapped.as_deref(), ok);
                        if let Some(local) = &local {
                            let unset = self.unset(local, text, other, field);
                            ok = self.emit(format!("or i1 {unset}, {ok}"));
                        }
                        self.claim(&ok,&format!("sets {field} so that {other} is more than its note says, and so reaches"));
                    }
                    "until" if text == field => {
                        let key = (object.clone(), structure.into(), field.into());
                        let (start, at) = if let Some((at, ptr)) = self.started.get(&key).cloned() {
                            (self.emit(format!("ptrtoint ptr {ptr} to i64")), at)
                        } else {
                            let start = self.read_field(base, structure, other)?;
                            let end = self.read_field(base, structure, field)?;
                            let extent = self.emit(format!("sub nuw i64 {end}, {start}"));
                            (start, range(extent))
                        };
                        let end = self.emit(format!("ptrtoint ptr {value} to i64"));
                        let size = self.emit(format!("sub i64 {end}, {start}"));
                        self.test(at, &size, &format!("moves the end of {other} to"), None);
                    }
                    _ => (),
                }
            }
        }
        if let Some(local) = &local {
            if kind == "ptr"
                && self
                    .field_notes(structure, field)
                    .iter()
                    .any(|n| n.starts_with("has:"))
            {
                self.keep_room(local, index, value);
            }
            self.mark(local, index);
        }
        Ok(())
    }

    pub(super) fn structs_here(&mut self) {
        for (&r, (_, ty)) in &self.names {
            if ty.composite && !self.steady.contains_key(r) {
                self.here.push((r.into(), ty.structure.clone()));
            }
        }
        for (&r, (op, rest)) in &self.defs {
            match *op {
                "alloca" => {
                    if let Some(c) = rx!(r#"^%("?struct\.[-\w.]+"?)"#).captures(rest) {
                        self.here.push((r.into(), c[1].into()));
                    }
                }
                "getelementptr" => {
                    if let Some((_, structure, i)) = field(rest) {
                        if let Some((name, _)) = self.module.info.fields(structure).get(i) {
                            self.used
                                .entry(structure.into())
                                .or_default()
                                .insert((*name).into());
                        }
                    }
                }
                _ => (),
            }
        }
        for (structure, used) in &mut self.used {
            let listed = self.module.info.fields(structure);
            let referenced = used.clone();
            for &(name, _) in listed {
                if let Some(notes) = self.lib.fields.get(&format!(
                    "{}.{name}",
                    structure.trim_start_matches("struct.")
                )) {
                    for s in notes {
                        if let Some(text) =
                            s.strip_prefix("has:").or_else(|| s.strip_prefix("until:"))
                        {
                            for word in rx!(r"[A-Za-z_]\w*").find_iter(text) {
                                if listed.iter().any(|f| f.0 == word.as_str()) {
                                    if referenced.contains(name) {
                                        used.insert(word.as_str().into());
                                    }
                                    self.dimensions
                                        .entry(structure.clone())
                                        .or_default()
                                        .insert(word.as_str().into());
                                }
                            }
                        }
                    }
                }
            }
        }
        // A struct that a local pointer is to, where the pointer is set once
        // and before anything else: what qr_plan* plan = plan_at(..) gives.
        for (op, rest) in self.defs.values() {
            if *op != "getelementptr" {
                continue;
            }
            let Some((base, structure, _)) = field(rest) else {
                continue;
            };
            let to = self.same(base);
            let Some(&at) = self.early.get(&to) else {
                continue;
            };
            if !self.here.iter().any(|(r, s)| *r == to && s == structure) {
                self.here.push((to.clone(), structure.into()));
                self.reached.insert(to, at);
            }
        }
        self.here.retain(|(_, s)| {
            let prefix = format!("{}.", s.trim_start_matches("struct."));
            self.lib.fields.keys().any(|k| k.starts_with(&prefix))
        });
    }
}
