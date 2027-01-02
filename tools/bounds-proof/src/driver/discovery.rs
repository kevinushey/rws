//! Rank the open checks by the pointer they use, and try candidate
//! contracts in memory. Changes at callers count just as much as changes
//! at the definition, including calls from other translation units.
use super::*;
use std::cmp::Reverse;
use std::collections::BTreeMap;

#[derive(Debug, Default)]
pub struct Group {
    pub name: String,
    pub open: usize,
    pub unknown: usize,
    pub conditional: usize,
}

impl Report {
    pub fn patterns(&self) -> Vec<Group> {
        self.group_by(|f, id| {
            if let Some(kind) = f.indices.get(&id) {
                return kind.to_string();
            }
            let what = &f.checks[id].what;
            match what.split_whitespace().next() {
                Some("gives" | "calls") => "call contract",
                Some("sets" | "moves" | "changes") => "field contract",
                Some("returns") => "return contract",
                Some("reads" | "writes" | "takes") => "other access",
                _ => "other claim",
            }
            .into()
        })
    }

    pub fn groups(&self) -> Vec<Group> {
        self.group_by(|f, id| {
            let c = &f.checks[id];
            f.origins.get(&id).map_or_else(
                || format!("{}:{}() {}", c.file, c.function, c.what),
                ToString::to_string,
            )
        })
    }

    fn group_by(&self, label: impl Fn(&FileReport, usize) -> String) -> Vec<Group> {
        let mut groups = BTreeMap::new();
        for f in &self.files {
            for id in f.left.union(&f.conditional) {
                let name = label(f, *id);
                let group = groups.entry(name.clone()).or_insert_with(|| Group {
                    name,
                    ..Group::default()
                });
                group.open += usize::from(f.left.contains(id));
                group.unknown += usize::from(f.sizeless.contains(id) && f.left.contains(id));
                group.conditional += usize::from(f.conditional.contains(id));
            }
        }
        let mut groups: Vec<_> = groups.into_values().collect();
        groups.sort_by_key(|g| Reverse(g.open + g.conditional));
        groups
    }
}

#[derive(Debug)]
pub struct Trial {
    pub note: String,
    pub closed: usize,
    pub added: usize,
    pub conditional: isize,
    pub unknown: isize,
}

impl Trial {
    pub fn net(&self) -> isize {
        self.closed as isize - self.added as isize - self.conditional
    }

    fn compare(note: String, before: &Report, after: &Report) -> Self {
        let mut t = Self {
            note,
            closed: 0,
            added: 0,
            conditional: 0,
            unknown: 0,
        };
        for (a, b) in before.files.iter().zip(&after.files) {
            if b.reused {
                continue;
            }
            // A note can insert new checks ahead of old ones. Match by
            // source location and operation, retaining repeated accesses.
            let mut delta = BTreeMap::new();
            for (file, sign) in [(a, -1isize), (b, 1)] {
                t.conditional += sign * file.conditional.len() as isize;
                t.unknown += sign * file.left.intersection(&file.sizeless).count() as isize;
                for &id in &file.left {
                    *delta.entry(&file.checks[id]).or_insert(0isize) += sign;
                }
            }
            for n in delta.into_values() {
                if n > 0 {
                    t.added += n as usize;
                } else {
                    t.closed += n.unsigned_abs();
                }
            }
        }
        t
    }
}

impl Compiler {
    pub fn suggest(
        &self,
        sources: &[Source],
        options: &Options,
        limit: usize,
    ) -> Result<(Report, Vec<Trial>)> {
        ensure!(
            !options.reach && !options.quick,
            "suggestions require the full prover"
        );
        let study = Study::new(self, sources)?;
        // --only chooses the sites to learn from. All the translation
        // units still take part in evaluating the proposed note.
        let all = Options {
            only: "",
            groups: true,
            audit: true,
            ..*options
        };
        let mut base = study.check(&study.library, &all, None)?;
        // A return contract needs a definition where we can check it.
        // A signature alone would let a trial assume the guessed length.
        let definitions: Set<_> = study
            .modules
            .iter()
            .zip(sources)
            .filter(|(_, s)| s.checked())
            .flat_map(|(module, _)| module.defined_functions())
            .collect();
        let mut counts = BTreeMap::new();
        for (s, module) in sources.iter().zip(&study.modules) {
            if !s.name.contains(options.only) {
                continue;
            }
            let Some(f) = base.files.iter().find(|f| f.name == s.name) else {
                continue;
            };
            for id in f.left.union(&f.conditional) {
                if let Some(origin) = f.origins.get(id) {
                    if matches!(origin, Origin::Result(key) if !definitions.contains(key)) {
                        continue;
                    }
                    for (i, candidate) in origin
                        .candidates(&study.library, module)
                        .into_iter()
                        .enumerate()
                    {
                        *counts.entry((i, candidate)).or_insert(0usize) += 1;
                    }
                }
            }
        }
        let mut ranked: Vec<_> = counts.into_iter().collect();
        ranked.sort_by_key(|(_, n)| Reverse(*n));
        let mut trials = vec![];
        for ((_, candidate), _) in ranked.into_iter().take(limit) {
            let mut library = study.library.clone();
            candidate.apply(&mut library);
            let trial = study
                .check(&library, &all, Some(&base))
                .with_context(|| format!("trying {candidate}"))?;
            base.proof_time += trial.proof_time;
            base.functions += trial.functions;
            trials.push(Trial::compare(candidate.to_string(), &base, &trial));
            base.limits.extend(trial.limits);
        }
        trials.sort_by_key(|t| (Reverse(t.net()), t.unknown, t.note.clone()));
        Ok((base, trials))
    }
}
