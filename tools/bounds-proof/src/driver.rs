//! Compile the sources, share their notes and signatures, and instrument
//! each translation unit. Both the CLI and the regression tests use this
//! pipeline. Only Clang runs outside the current process.
pub use crate::instrument::Check;
use crate::instrument::{Library, Module};
use anyhow::{ensure, Context, Result};
use rayon::prelude::*;
use rustc_hash::FxHashSet as Set;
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

pub struct FileReport {
    pub name: String,
    pub checks: Vec<Check>,
    pub clang: Set<usize>,
    pub sizeless: Set<usize>,
    pub left: Set<usize>,
}

pub struct Report {
    pub files: Vec<FileReport>,
    pub functions: usize,
    pub proof_time: Duration,
}

pub struct Options<'a> {
    pub only: &'a str,
    pub reach: bool,
    pub quick: bool,
    pub seconds: f64,
}

impl Default for Options<'_> {
    fn default() -> Self {
        Self {
            only: "",
            reach: false,
            quick: false,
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
        let modules = sources
            .par_iter()
            .map(|s| Module::new(&s.name, &s.text))
            .collect::<Result<Vec<_>>>()?;
        let mut library = Library::default();
        for module in &modules {
            module.collect(&mut library);
        }
        // The Zstandard wrapper contributes signatures only. Even with
        // --only, collect contracts from all sources before filtering.
        let tested = modules
            .par_iter()
            .zip(sources)
            .filter(|(_, s)| s.name != "rws-zstd.c" && s.name.contains(options.only))
            .map(|(module, s)| {
                let instrumented = module.instrument(&library, options.reach)?;
                let path = s.path.with_extension(if options.reach {
                    "ll.reach.ll"
                } else {
                    "ll.tests.ll"
                });
                fs::write(&path, instrumented.text)?;
                let optimized = self.optimize(&path, false)?;
                let clang: Set<_> = rx!(r"call void @rws\.unproved\.(\d+)\(\)")
                    .captures_iter(&optimized)
                    .map(|c| c[1].parse::<usize>().unwrap())
                    .collect();
                let mut bodies = vec![];
                if !clang.is_empty() && !options.quick {
                    let plain = self.optimize(&path, true)?;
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
                };
                Ok((report, bodies))
            })
            .collect::<Result<Vec<_>>>()?;
        drop(modules);
        let (mut files, bodies): (Vec<_>, Vec<_>) = tested.into_iter().unzip();
        let mut jobs: Vec<_> = bodies
            .iter()
            .enumerate()
            .flat_map(|(i, list)| list.iter().map(move |body| (i, body)))
            .collect();
        jobs.sort_by_key(|(_, body)| std::cmp::Reverse(body.len()));
        let start = Instant::now();
        // Let the next available worker take the largest remaining
        // function. Splitting a sorted slice gives one worker a batch of
        // the most expensive proofs, leaving the others idle.
        let results: Vec<_> = jobs
            .iter()
            .par_bridge()
            .map(|&(i, body)| (i, crate::unproved(body, &files[i].clang, options.seconds)))
            .collect();
        for (i, ids) in results {
            files[i].left.extend(ids);
        }
        Ok(Report {
            files,
            functions: jobs.len(),
            proof_time: start.elapsed(),
        })
    }
}
