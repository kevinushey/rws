use anyhow::Result;
use bounds_proof::driver::{self, Compiler, Options, Report};
use std::collections::BTreeSet;

fn open(report: &Report) -> BTreeSet<&str> {
    report
        .files
        .iter()
        .flat_map(|f| f.left.iter().map(|i| f.checks[*i].function.as_str()))
        .collect()
}

#[test]
fn only_what_a_function_can_come_to() -> Result<()> {
    let case = driver::root().join("tools/bounds-proof/tests/fixtures/reached");
    let compiler = Compiler::new(
        std::env::var_os("CLANG")
            .unwrap_or_else(|| "clang".into())
            .into(),
    )?;
    let flags = vec![
        "-std=gnu99".into(),
        format!("-I{}", driver::root().join("src").display()),
        "-include".into(),
        case.parent()
            .unwrap()
            .join("prelude.h")
            .display()
            .to_string(),
    ];
    let work = tempfile::tempdir()?;
    let sources = compiler.compile(&[case.join("case.c")], &flags, work.path())?;
    let options = Options {
        seconds: f64::INFINITY,
        ..Options::default()
    };

    let mut report = compiler.check(&sources, &options)?;
    assert_eq!(open(&report), BTreeSet::from(["apart", "handed", "inside"]));
    let checks = report.files[0].checks.len();

    // A function handed on to be called counts; one that only another
    // entry point calls does not.
    report.only_from(&sources, &["start".into()])?;
    assert_eq!(open(&report), BTreeSet::from(["handed", "inside"]));
    assert!(report.files[0].outside.len() < checks);
    assert!(!report.files[0].outside.is_empty());

    let mut report = compiler.check(&sources, &options)?;
    report.only_from(&sources, &["other".into()])?;
    assert_eq!(open(&report), BTreeSet::from(["apart"]));

    assert!(report.only_from(&sources, &["nothing".into()]).is_err());

    let mut report = compiler.check(
        &sources,
        &Options {
            seconds: 0.0,
            profile: true,
            ..options
        },
    )?;
    assert!(report
        .limits
        .iter()
        .any(|(_, name, why)| name == "start" && *why == "time"));
    assert!(report
        .limits
        .iter()
        .any(|(_, name, why)| name == "other" && *why == "time"));
    report.only_from(&sources, &["start".into()])?;
    assert!(report.profile.keys().any(|(_, name)| name == "start"));
    assert!(report.profile.keys().all(|(_, name)| name != "other"));
    assert!(report.limits.iter().any(|(_, name, _)| name == "start"));
    assert!(report.limits.iter().all(|(_, name, _)| name != "other"));
    Ok(())
}
