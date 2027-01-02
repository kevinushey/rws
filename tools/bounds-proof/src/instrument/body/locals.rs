//! Follow which fields of a local struct have been set. Until the fields
//! that a note names are all set, the note is not checked and not relied
//! on: an initializer sets a pointer and its count one after the other,
//! and what the other held before is not a value to check against.
use super::*;

impl Body<'_> {
    pub(super) fn local(&self, base: &str) -> Option<String> {
        let base = self.same(base);
        self.followed.contains_key(&base).then_some(base)
    }

    fn flag(&self, local: &str, index: usize) -> Option<String> {
        let structure = self.followed.get(local)?;
        let kind = self.member(structure, index).ok()?;
        let scalar = kind == "ptr"
            || kind
                .strip_prefix('i')
                .and_then(|n| n.parse::<u32>().ok())
                .is_some_and(|n| n <= 64);
        scalar.then(|| beside(local, &format!("set.{index}")))
    }

    fn sized_fields(&self, structure: &str) -> Vec<usize> {
        let fields = self.module.info.fields(structure);
        (0..fields.len())
            .filter(|&i| {
                self.field_notes(structure, fields[i].0)
                    .iter()
                    .any(|n| n.starts_with("has:"))
            })
            .collect()
    }

    // What a local struct holds before it is set is unknown. Left
    // undefined, a check against such a field would be taken to pass.
    pub(super) fn follow(&mut self, local: &str, structure: &str) {
        self.followed.insert(local.into(), structure.into());
        for i in 0..self.module.info.fields(structure).len() {
            let Some(flag) = self.flag(local, i) else {
                continue;
            };
            let kind = self.member(structure, i).unwrap();
            self.out.push(format!("  {flag} = alloca i1"));
            self.out.push(format!("  store i1 false, ptr {flag}"));
            if kind != "ptr" {
                let mut value = self.emit("call i64 @rws.unknown()");
                if kind != "i64" {
                    value = self.emit(format!("trunc i64 {value} to {kind}"));
                }
                let at = self.emit(format!(
                    "getelementptr %{structure}, ptr {local}, i32 0, i32 {i}"
                ));
                self.out.push(format!("  store {kind} {value}, ptr {at}"));
            }
        }
        for i in self.sized_fields(structure) {
            for part in ["o", "n"] {
                let slot = beside(local, &format!("room.{i}.{part}"));
                self.out.push(format!("  {slot} = alloca i64"));
                self.out.push(format!("  store i64 0, ptr {slot}"));
            }
            let valid = beside(local, &format!("valid.{i}"));
            self.out.push(format!("  {valid} = alloca i1"));
            self.out.push(format!("  store i1 false, ptr {valid}"));
        }
    }

    // After a call that is given the struct, or a copy over it, every
    // field counts as set, by what is trusted to keep the notes.
    fn reset(&mut self, local: &str, set: bool) {
        let structure = self.followed[local].clone();
        for i in 0..self.module.info.fields(&structure).len() {
            if let Some(flag) = self.flag(local, i) {
                self.out.push(format!("  store i1 {set}, ptr {flag}"));
            }
        }
        for i in self.sized_fields(&structure) {
            let valid = beside(local, &format!("valid.{i}"));
            self.out.push(format!("  store i1 false, ptr {valid}"));
        }
    }

    pub(super) fn begin(&mut self, ptr: &str) {
        if let Some(local) = self.local(ptr) {
            self.reset(&local, false);
        }
    }

    // A write that is not a store to a field here: a copy, or a store
    // through a pointer that may be to any struct whose address was taken.
    pub(super) fn written(&mut self, ptr: &str) {
        let root = self.root(&self.same(ptr)).map(str::to_owned);
        for local in self.followed.keys().cloned().collect::<Vec<_>>() {
            let reached = match &root {
                Some(root) => *root == local,
                None => self.escapes.contains(&local),
            };
            if reached {
                self.reset(&local, true);
            }
        }
    }

    // A call can write a struct that it is given, and any that a pointer
    // to was stored where the callee may find it.
    pub(super) fn given(&mut self, pointers: &[(usize, &str)]) {
        for local in self.followed.keys().cloned().collect::<Vec<_>>() {
            let reached = self.loose.contains(&local)
                || pointers
                    .iter()
                    .any(|p| self.root(&self.same(p.1)) == Some(local.as_str()));
            if reached {
                self.reset(&local, true);
            }
        }
    }

    // A struct that is read as a whole, by a copy of it or by a callee
    // that cannot set it, has to have the fields that its notes name.
    pub(super) fn whole(&mut self, ptr: &str, what: &str) {
        let Some(local) = self.local(ptr) else {
            return;
        };
        let structure = self.followed[&local].clone();
        let mut text = String::new();
        for &(field, _) in self.module.info.fields(&structure) {
            for note in self.field_notes(&structure, field) {
                if let Some((kind, rest)) = note.split_once(':') {
                    if matches!(kind, "has" | "where" | "most") {
                        text.push_str(&format!("{field} {rest} "));
                    }
                }
            }
        }
        let unset = self.unset(&local, &text, "", "");
        if unset != "false" {
            let set = self.emit(format!("xor i1 {unset}, true"));
            self.claim(&set, what);
        }
    }

    // The temporary of a compound literal has no scope of its own: it is
    // done with once it is copied, and set afresh the next time round.
    pub(super) fn copied(&mut self, from: &str) {
        self.whole(
            from,
            "copies a struct before its fields are set, and so reaches",
        );
        if let Some(local) = self.local(from) {
            if !self.scoped.contains(&local) {
                self.reset(&local, false);
            }
        }
    }

    pub(super) fn mark(&mut self, local: &str, index: usize) {
        if let Some(flag) = self.flag(local, index) {
            self.out.push(format!("  store i1 true, ptr {flag}"));
        }
    }

    // Whether a field that the note names is yet to be set, leaving
    // out the one that is being set now.
    pub(super) fn unset(&mut self, local: &str, text: &str, also: &str, now: &str) -> String {
        let structure = self.followed[local].clone();
        let fields = self.module.info.fields(&structure);
        let mut any = "false".to_owned();
        for (i, &(name, _)) in fields.iter().enumerate() {
            let named = name == also
                || rx!(r"[A-Za-z_]\w*")
                    .find_iter(text)
                    .any(|m| m.as_str() == name);
            if !named || name == now {
                continue;
            }
            if let Some(flag) = self.flag(local, i) {
                let set = self.emit(format!("load i1, ptr {flag}"));
                let not = self.emit(format!("xor i1 {set}, true"));
                any = if any == "false" {
                    not
                } else {
                    self.emit(format!("or i1 {any}, {not}"))
                };
            }
        }
        any
    }

    pub(super) fn keep_room(&mut self, local: &str, index: usize, value: &str) {
        let at = self.bounds(value);
        for (part, n) in ["o", "n"].into_iter().zip(at) {
            let slot = beside(local, &format!("room.{index}.{part}"));
            self.out.push(format!("  store i64 {n}, ptr {slot}"));
        }
        let valid = beside(local, &format!("valid.{index}"));
        self.out.push(format!("  store i1 true, ptr {valid}"));
    }

    // The room of the pointer that was last stored in the field here,
    // and none where something else may have set it since.
    pub(super) fn kept_room(&mut self, local: &str, index: usize) -> Bounds {
        let valid = beside(local, &format!("valid.{index}"));
        let valid = self.emit(format!("load i1, ptr {valid}"));
        ["o", "n"].map(|part| {
            let slot = beside(local, &format!("room.{index}.{part}"));
            let n = self.emit(format!("load i64, ptr {slot}"));
            self.emit(format!("select i1 {valid}, i64 {n}, i64 0"))
        })
    }
}
