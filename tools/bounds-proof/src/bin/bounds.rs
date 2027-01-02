//! Run the bounds checker on the rws library.
use anyhow::Result;
use bounds_proof::driver::{self, Compiler, Options, Report};
use clap::Parser;
use std::collections::BTreeSet;
use std::num::NonZeroUsize;
use std::path::PathBuf;
use std::process::ExitCode;
use std::time::Instant;

#[derive(Parser)]
#[command(about = "Check that accesses in the rws library stay within bounds")]
struct Args {
    /// Clang executable
    #[arg(long, env = "CLANG", default_value = "clang")]
    clang: PathBuf,
    /// Additional whitespace-separated flags for compiling C
    #[arg(long, default_value = "", allow_hyphen_values = true)]
    flags: String,
    /// Check files whose names contain this string
    #[arg(long, default_value = "")]
    only: String,
    /// Keep the generated LLVM IR in this directory
    #[arg(long)]
    keep: Option<PathBuf>,
    /// Report totals for each source
    #[arg(long)]
    stats: bool,
    /// Write proof and total wall times to stderr
    #[arg(long)]
    timings: bool,
    /// Show per-function proof times and solver cache statistics on stderr
    #[arg(long)]
    profile: bool,
    /// List the limits reached by each function on stderr
    #[arg(long)]
    limits: bool,
    /// Worker threads for compilation and proof (default: three quarters of available CPUs)
    #[arg(short, long, value_name = "N")]
    jobs: Option<NonZeroUsize>,
    /// Run only the Clang stage
    #[arg(long)]
    quick: bool,
    /// Time limit per function in seconds, or inf for no deadline
    #[arg(long, default_value = "30")]
    seconds: f64,
    /// Report tests that appear unreachable even when allowed to fail
    #[arg(long)]
    reach: bool,
    /// Recheck later accesses without assuming earlier open checks passed
    #[arg(long, conflicts_with = "reach")]
    audit: bool,
    /// Group checks by pointer origin instead of listing individual sites
    #[arg(long, conflicts_with = "reach")]
    groups: bool,
    /// Report only the checks of functions that these, separated by commas, can come to
    #[arg(
        long,
        value_name = "FUNCTIONS",
        value_delimiter = ',',
        conflicts_with = "suggest"
    )]
    from: Vec<String>,
    /// Try N inferred contracts independently and audit their library-wide effects
    #[arg(long, value_name = "N", conflicts_with_all = ["reach", "quick"])]
    suggest: Option<usize>,
}

fn report(args: &Args, report: &Report) -> bool {
    let mut messages = BTreeSet::new();
    let mut total = [0usize; 4];
    let audit = args.audit || args.suggest.is_some();
    let mut extra = 0;
    for f in &report.files {
        if args.reach {
            for (i, c) in f.checks.iter().enumerate() {
                if !f.left.contains(&i) && !f.outside.contains(&i) {
                    println!(
                        "{}:{}: {}() has what is taken to be never come to: {}",
                        c.file, c.line, c.function, c.what
                    );
                }
            }
            continue;
        }
        let counts = [
            f.checks.len() - f.outside.len(),
            f.clang.len(),
            f.left.len(),
            f.left.intersection(&f.sizeless).count(),
        ];
        for (t, n) in total.iter_mut().zip(counts) {
            *t += n;
        }
        extra += f.conditional.len();
        if args.stats {
            let [n, clang, left, unknown] = counts;
            print!(
                "{:22} {n:5} tests, {clang:4} left by clang, {left:4} left, {unknown:4} of them of no known size",
                f.name
            );
            if audit {
                print!(", {:4} conditional", f.conditional.len());
            }
            println!();
        }
        if !args.groups && args.suggest.is_none() {
            for i in f.left.union(&f.conditional) {
                messages.insert((
                    &f.checks[*i],
                    !f.sizeless.contains(i),
                    f.conditional.contains(i),
                ));
            }
        }
    }
    if args.groups {
        for (name, rows) in [
            ("index or check", report.patterns()),
            ("pointer or operation", report.groups()),
        ] {
            let header = if audit { "  conditional" } else { "" };
            println!("  open  unknown{header}  {name}");
            for g in rows {
                print!("{:6} {:8}", g.open, g.unknown);
                if audit {
                    print!(" {:12}", g.conditional);
                }
                println!("  {}", g.name);
            }
        }
    }
    for &(c, known, conditional) in &messages {
        if conditional {
            print!("conditional: ");
        }
        let suffix = if known {
            "that may not be there"
        } else {
            "of which nothing says how much there is"
        };
        println!(
            "{}:{}: {}() {} memory {suffix}",
            c.file, c.line, c.function, c.what
        );
    }
    if !args.reach && !report.files.is_empty() {
        let [n, clang, left, unknown] = total;
        if audit {
            println!(
                "{extra} additional conditional checks, {} open after audit",
                left + extra
            );
        }
        println!("{n} tests, {clang} left by clang, {left} left, {unknown} of no known size");
    } else {
        println!();
    }
    total[2] != 0 || extra != 0
}

fn run(args: Args) -> Result<ExitCode> {
    let start = Instant::now();
    let temp;
    let dir = if let Some(path) = &args.keep {
        path.as_path()
    } else {
        temp = tempfile::tempdir()?;
        temp.path()
    };
    let mut flags = vec![
        "-std=gnu99".into(),
        format!("-I{}", driver::root().join("inst/include").display()),
    ];
    flags.extend(args.flags.split_whitespace().map(str::to_owned));
    let compiler = Compiler::new(args.clang.clone())?;
    let sources = compiler.compile(&driver::library_sources()?, &flags, dir)?;
    let options = Options {
        only: &args.only,
        quick: args.quick,
        reach: args.reach,
        seconds: args.seconds,
        audit: args.audit,
        groups: args.groups,
        profile: args.profile,
    };
    let (mut results, trials) = match args.suggest {
        Some(limit) => compiler.suggest(&sources, &options, limit)?,
        None => (compiler.check(&sources, &options)?, vec![]),
    };
    if !args.from.is_empty() {
        results.only_from(&sources, &args.from)?;
    }
    let failed = report(&args, &results);
    if args.suggest.is_some() {
        println!("Independent trials, net checks closed after audit");
        println!("   net  closed  added  Δconditional  Δunknown  proposed annotation");
        for t in trials {
            println!(
                "{:+6}  {:6}  {:5}  {:+12}  {:+8}  {}",
                t.net(),
                t.closed,
                t.added,
                t.conditional,
                t.unknown,
                t.note
            );
        }
    }
    if args.limits {
        for (file, function, limit) in &results.limits {
            eprintln!("{file}: {function}() reached the {limit} limit");
        }
    }
    if args.profile {
        let mut rows: Vec<_> = results.profile.iter().collect();
        rows.sort_by_key(|(key, stats)| (std::cmp::Reverse(stats.elapsed), *key));
        eprintln!("  seconds  runs      hits    misses  resets  source and function");
        for ((file, name), stats) in rows {
            eprintln!(
                "{:9.4} {:5} {:9} {:9} {:7}  {file} {name}",
                stats.elapsed.as_secs_f64(),
                stats.runs,
                stats.hits,
                stats.misses,
                stats.resets,
            );
        }
    }
    if args.timings || args.profile {
        eprintln!(
            "{} functions, {:.3}s proving, {:.3}s total",
            results.functions,
            results.proof_time.as_secs_f64(),
            start.elapsed().as_secs_f64()
        );
    }
    Ok(if failed {
        ExitCode::FAILURE
    } else {
        ExitCode::SUCCESS
    })
}

fn main() -> ExitCode {
    let args = Args::parse();
    let cores = std::thread::available_parallelism().map_or(2, usize::from);
    let jobs = args.jobs.map_or((cores * 3 / 4).max(1), NonZeroUsize::get);
    let result = rayon::ThreadPoolBuilder::new()
        .num_threads(jobs)
        .stack_size(16 << 20)
        .build()
        .map_err(anyhow::Error::from)
        .and_then(|pool| pool.install(|| run(args)));
    match result {
        Ok(code) => code,
        Err(error) => {
            eprintln!("{error:#}");
            ExitCode::from(2)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn worker_count() {
        assert!(Args::try_parse_from(["bounds", "--jobs", "0"]).is_err());
        let args = Args::try_parse_from(["bounds", "-j", "2", "--limits"]).unwrap();
        assert_eq!(args.jobs.unwrap().get(), 2);
        assert!(args.limits);
    }
}
