//! Compile the sources, share their notes and signatures, and instrument
//! each translation unit. Both the CLI and the regression tests use this
//! pipeline. Only Clang runs outside the current process.
mod discovery;
mod reached;
pub use crate::instrument::{Check, Origin};
use crate::instrument::{Library, Module, Pass};
use anyhow::{ensure, Context, Result};
pub use discovery::{Group, Trial};
use rayon::prelude::*;
use rustc_hash::{FxHashMap as Map, FxHashSet as Set};
use std::collections::BTreeSet;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

const KEEP: &[&str] = &[
    "-mllvm",
    "-opt-disable=drop-unnecessary-assumes",
    "-mllvm",
    "-opt-bisect-verbose=0",
];
const OPTIMIZE: &[&str] = &[
    "-O2",
    "-fno-vectorize",
    "-fno-slp-vectorize",
    "-fno-unroll-loops",
    "-mllvm",
    "-inline-threshold=5000",
];
const PLAIN: &[&str] = &[
    "indvars-predicate-loops=false",
    "disable-lftr",
    "indvars-widen-indvars=false",
    "enable-nontrivial-unswitch=false",
    "replexitval=never",
];

pub struct Compiler {
    clang: PathBuf,
    keep_assumes: bool,
}

pub struct Source {
    name: String,
    path: PathBuf,
    text: String,
}

impl Source {
    // The Zstandard wrapper supplies signatures, but its body is never checked.
    fn checked(&self) -> bool {
        self.name != "rws-zstd.c"
    }
}

#[derive(Clone)]
pub struct FileReport {
    pub name: String,
    pub checks: Vec<Check>,
    pub clang: Set<usize>,
    pub sizeless: Set<usize>,
    pub origins: Map<usize, Origin>,
    pub indices: Map<usize, &'static str>,
    // Open only after removing earlier, unproved conditions.
    pub conditional: Set<usize>,
    reused: bool,
    pub left: Set<usize>,
    // In functions that the report was asked to leave out.
    pub outside: Set<usize>,
}

pub struct Report {
    pub files: Vec<FileReport>,
    pub functions: usize,
    pub proof_time: Duration,
    /// Source, LLVM function and limit, once across all passes.
    pub limits: BTreeSet<(String, String, &'static str)>,
    /// Per source and LLVM function, only when requested.
    pub profile: Map<(String, String), crate::Profile>,
}

impl Report {
    fn add_work(&mut self, other: &mut Self) {
        self.proof_time += other.proof_time;
        self.functions += other.functions;
        self.limits.append(&mut other.limits);
        for (key, stats) in other.profile.drain() {
            *self.profile.entry(key).or_default() += stats;
        }
    }
}

#[derive(Clone, Copy)]
pub struct Options<'a> {
    pub only: &'a str,
    pub reach: bool,
    pub quick: bool,
    pub audit: bool,
    pub groups: bool,
    pub profile: bool,
    pub seconds: f64,
}

impl Default for Options<'_> {
    fn default() -> Self {
        Self {
            only: "",
            reach: false,
            quick: false,
            audit: false,
            groups: false,
            profile: false,
            seconds: 30.0,
        }
    }
}

pub fn root() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR"))
        .parent()
        .unwrap()
        .parent()
        .unwrap()
        .to_owned()
}

pub fn library_sources() -> Result<Vec<PathBuf>> {
    let root = root();
    let list = fs::read_to_string(root.join("cmake/sources.txt"))?;
    Ok(list
        .split_whitespace()
        .map(|name| root.join(name))
        .collect())
}

fn run(command: &mut Command, output: &Path) -> Result<String> {
    let done = command
        .arg("-o")
        .arg(output)
        .output()
        .with_context(|| format!("could not run {command:?}"))?;
    ensure!(
        done.status.success(),
        "{command:?}\n{}",
        String::from_utf8_lossy(&done.stderr)
    );
    let text =
        fs::read_to_string(output).with_context(|| format!("cannot read {}", output.display()))?;
    // The IR parser matches whole lines, including the closing brace.
    Ok(if text.contains("\r\n") {
        text.replace("\r\n", "\n")
    } else {
        text
    })
}

impl Compiler {
    pub fn new(clang: PathBuf) -> Result<Self> {
        // Clang 22 and newer can drop assumptions. Probe rather than
        // relying on a vendor version number.
        let keep_assumes = Command::new(&clang)
            .args(["-x", "c", "-fsyntax-only"])
            .args(KEEP)
            .arg("-")
            .stdin(Stdio::null())
            .output()
            .with_context(|| format!("cannot run {}", clang.display()))?
            .status
            .success();
        Ok(Self {
            clang,
            keep_assumes,
        })
    }

    pub fn compile(&self, files: &[PathBuf], flags: &[String], dir: &Path) -> Result<Vec<Source>> {
        fs::create_dir_all(dir)?;
        files
            .par_iter()
            .map(|file| {
                let name = file
                    .file_name()
                    .context("missing file name")?
                    .to_string_lossy()
                    .into_owned();
                let path = dir.join(&name).with_extension("ll");
                let mut cmd = Command::new(&self.clang);
                cmd.args([
                    "-S",
                    "-emit-llvm",
                    "-O1",
                    "-Xclang",
                    "-disable-llvm-passes",
                    "-g",
                    "-fwrapv",
                    "-fno-strict-aliasing",
                    "-fno-eliminate-unused-debug-types",
                    "-w",
                    "-DRWS_CHECK_BOUNDS",
                    "-D_FORTIFY_SOURCE=0",
                ])
                .args(flags)
                .arg(file);
                let text = run(&mut cmd, &path)?;
                Ok(Source { name, path, text })
            })
            .collect()
    }

    fn optimize(&self, path: &Path, plain: bool) -> Result<String> {
        let mut cmd = Command::new(&self.clang);
        cmd.args(["-x", "ir", "-S", "-emit-llvm", "-w"])
            .args(OPTIMIZE);
        if plain {
            for flag in PLAIN {
                cmd.arg("-mllvm").arg(format!("-{flag}"));
            }
        }
        if self.keep_assumes {
            cmd.args(KEEP);
        }
        cmd.arg(path);
        let out = path.with_extension(if plain { "ll.plain" } else { "ll.out" });
        run(&mut cmd, &out)
    }

    pub fn check(&self, sources: &[Source], options: &Options) -> Result<Report> {
        let study = Study::new(self, sources)?;
        study.check(&study.library, options, None)
    }
}

struct Study<'a> {
    compiler: &'a Compiler,
    sources: &'a [Source],
    modules: Vec<Module<'a>>,
    library: Library,
}

impl<'a> Study<'a> {
    fn new(compiler: &'a Compiler, sources: &'a [Source]) -> Result<Self> {
        let modules = sources
            .par_iter()
            .map(|s| Module::new(&s.name, &s.text))
            .collect::<Result<Vec<_>>>()?;
        let mut library = Library::default();
        for module in &modules {
            module.collect(&mut library);
        }
        Ok(Self {
            compiler,
            sources,
            modules,
            library,
        })
    }

    fn check(
        &self,
        library: &Library,
        options: &Options,
        baseline: Option<&Report>,
    ) -> Result<Report> {
        ensure!(
            !options.audit || !options.reach,
            "an audit requires ordinary checks"
        );
        let mut report = self.pass(library, options, baseline, None)?;
        if options.audit {
            // Recheck just those files with newly open obligations. Every
            // iteration removes at least one more guard, so this terminates
            // even for a chain of accesses that conceal one another.
            let mut pending: Map<_, _> = report
                .files
                .iter()
                .filter(|f| !f.left.is_empty() && !f.reused)
                .map(|f| (f.name.clone(), f.left.clone()))
                .collect();
            while !pending.is_empty() {
                let mut more = self.pass(library, options, None, Some(&pending))?;
                report.add_work(&mut more);
                let mut next = Map::default();
                for check in more.files {
                    let file = report
                        .files
                        .iter_mut()
                        .find(|f| f.name == check.name)
                        .unwrap();
                    ensure!(
                        file.checks == check.checks,
                        "audit changed check ids in {}",
                        file.name
                    );
                    let ignored = &pending[&file.name];
                    if !check.left.is_subset(ignored) {
                        file.conditional.extend(check.left.difference(ignored));
                        next.insert(
                            file.name.clone(),
                            file.left.union(&file.conditional).copied().collect(),
                        );
                    }
                }
                pending = next;
            }
        }
        Ok(report)
    }

    fn pass(
        &self,
        library: &Library,
        options: &Options,
        baseline: Option<&Report>,
        pending: Option<&Map<String, Set<usize>>>,
    ) -> Result<Report> {
        let tested = self
            .modules
            .par_iter()
            .zip(self.sources)
            .filter(|(_, s)| {
                s.checked()
                    && s.name.contains(options.only)
                    && pending.is_none_or(|p| p.contains_key(&s.name))
            })
            .map(|(module, s)| {
                let (pass, ext) = if let Some(pending) = pending {
                    (Pass::Audit(&pending[&s.name]), "ll.audit.ll")
                } else if options.reach {
                    (Pass::Reach, "ll.reach.ll")
                } else if baseline.is_some() {
                    (Pass::Normal, "ll.trial.ll")
                } else {
                    (Pass::Normal, "ll.tests.ll")
                };
                let instrumented =
                    module.instrument(library, pass, options.groups && pending.is_none())?;
                if let Some(base) = baseline {
                    let f = base.files.iter().find(|f| f.name == s.name).unwrap();
                    if f.checks == instrumented.checks
                        && f.sizeless == instrumented.sizeless
                        && fs::read(s.path.with_extension("ll.tests.ll"))?
                            == instrumented.text.as_bytes()
                    {
                        let mut reused = f.clone();
                        reused.reused = true;
                        return Ok((reused, vec![]));
                    }
                }
                let path = s.path.with_extension(ext);
                fs::write(&path, instrumented.text)?;
                let optimized = self.compiler.optimize(&path, false)?;
                let clang: Set<_> = rx!(r"call void @rws\.unproved\.(\d+)\(\)")
                    .captures_iter(&optimized)
                    .map(|c| c[1].parse::<usize>().unwrap())
                    .collect();
                let mut bodies = vec![];
                if !clang.is_empty() && !options.quick {
                    let plain = self.compiler.optimize(&path, true)?;
                    for found in rx!(r"(?ms)^define .*?^\}").find_iter(&plain) {
                        let body = found.as_str();
                        if rx!(r"@rws\.unproved\.(\d+)\(\)")
                            .captures_iter(body)
                            .any(|c| clang.contains(&c[1].parse::<usize>().unwrap()))
                        {
                            bodies.push(body.to_owned());
                        }
                    }
                }
                let left = if options.quick {
                    clang.clone()
                } else {
                    Set::default()
                };
                let report = FileReport {
                    name: s.name.clone(),
                    checks: instrumented.checks,
                    clang,
                    left,
                    sizeless: instrumented.sizeless,
                    origins: instrumented.origins,
                    indices: instrumented.indices,
                    conditional: Set::default(),
                    reused: false,
                    outside: Set::default(),
                };
                Ok((report, bodies))
            })
            .collect::<Result<Vec<_>>>()?;
        let (mut files, bodies): (Vec<_>, Vec<_>) = tested.into_iter().unzip();
        let mut jobs: Vec<_> = bodies
            .into_iter()
            .enumerate()
            .flat_map(|(i, list)| list.into_iter().map(move |body| (i, body)))
            .collect();
        jobs.sort_by_key(|(_, body)| std::cmp::Reverse(body.len()));
        let start = Instant::now();
        // Let the next available worker take the largest remaining
        // function. Splitting a sorted slice gives one worker a batch of
        // the most expensive proofs, leaving the others idle.
        // Own each body only until the worker has proved it. Returning
        // a reference to the IR would keep every body alive until the end.
        let functions = jobs.len();
        let results = jobs
            .into_iter()
            .par_bridge()
            .map(|(i, body)| {
                let limits = crate::Limits::default();
                let started = options.profile.then(Instant::now);
                let (left, mut stats) =
                    crate::prove(&body, &files[i].clang, options.seconds, &limits);
                if let Some(started) = started {
                    stats.elapsed = started.elapsed();
                    stats.runs = 1;
                }
                let hit = limits.0.into_inner();
                let name = if options.profile || !hit.is_empty() {
                    let line = body.lines().next().unwrap();
                    let (name, _) = reached::defines(line).context("missing function name")?;
                    Some(name.to_owned())
                } else {
                    None
                };
                Ok((i, left, name, hit, stats))
            })
            .collect::<Result<Vec<_>>>()?;
        let mut limits = BTreeSet::new();
        let mut profile = Map::default();
        for (i, ids, name, hit, stats) in results {
            let file = &mut files[i];
            file.left.extend(ids);
            if let Some(name) = name {
                for limit in hit {
                    limits.insert((file.name.clone(), name.clone(), limit));
                }
                if options.profile {
                    profile.insert((file.name.clone(), name), stats);
                }
            }
        }
        Ok(Report {
            files,
            functions,
            profile,
            proof_time: start.elapsed(),
            limits,
        })
    }
}
