//! Run the bounds checker on the rws library.
use anyhow::Result;
use bounds_proof::driver::{self, Compiler, Options, Report};
use clap::Parser;
use std::collections::BTreeSet;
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
    /// Run only the Clang stage
    #[arg(long)]
    quick: bool,
    /// Time limit per function in seconds, or inf for no deadline
    #[arg(long, default_value = "30")]
    seconds: f64,
    /// Report tests that appear unreachable even when allowed to fail
    #[arg(long)]
    reach: bool,
}

fn report(args: &Args, report: &Report) -> bool {
    let mut messages = BTreeSet::new();
    let mut total = [0usize; 4];
    for f in &report.files {
        if args.reach {
            for (i, c) in f.checks.iter().enumerate() {
                if !f.left.contains(&i) {
                    println!(
                        "{}:{}: {}() has what is taken to be never come to: {}",
                        c.file, c.line, c.function, c.what
                    );
                }
            }
            continue;
        }
        let counts = [
            f.checks.len(),
            f.clang.len(),
            f.left.len(),
            f.left.intersection(&f.sizeless).count(),
        ];
        for (t, n) in total.iter_mut().zip(counts) {
            *t += n;
        }
        if args.stats {
            let [n, clang, left, unknown] = counts;
            println!(
                "{:22} {n:5} tests, {clang:4} left by clang, {left:4} left, {unknown:4} of them of no known size",
                f.name
            );
        }
        for &i in &f.left {
            messages.insert((&f.checks[i], !f.sizeless.contains(&i)));
        }
    }
    for &(c, known) in &messages {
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
        println!("{n} tests, {clang} left by clang, {left} left, {unknown} of no known size");
    } else {
        println!();
    }
    !messages.is_empty()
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
    let results = compiler.check(
        &sources,
        &Options {
            only: &args.only,
            quick: args.quick,
            reach: args.reach,
            seconds: args.seconds,
        },
    )?;
    let failed = report(&args, &results);
    if args.timings {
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
    let result = rayon::ThreadPoolBuilder::new()
        .num_threads((cores * 3 / 4).max(1))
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
