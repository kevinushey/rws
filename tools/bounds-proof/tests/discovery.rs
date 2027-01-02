use anyhow::Result;
use bounds_proof::driver::{self, Compiler, Options};
use std::fs;

#[test]
fn discovery_and_audit() -> Result<()> {
    let case = driver::root().join("tools/bounds-proof/tests/fixtures/discovery");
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
    let files = [
        case.join("buffers.c"),
        case.join("caller.c"),
        case.join("rws-zstd.c"),
    ];
    let sources = compiler.compile(&files, &flags, work.path())?;
    let options = Options {
        seconds: f64::INFINITY,
        ..Options::default()
    };
    let ordinary = compiler.check(&sources, &options)?;
    let ir = work.path().join("buffers.ll.tests.ll");
    let original = fs::read(&ir)?;
    let (base, trials) = compiler.suggest(
        &sources,
        &Options {
            only: "buffers",
            profile: true,
            ..options
        },
        10,
    )?;
    assert_eq!(fs::read(ir)?, original);
    assert!(ordinary.profile.is_empty());
    assert_eq!(
        base.profile.values().map(|p| p.runs).sum::<usize>(),
        base.functions
    );
    assert!(base.profile.values().any(|p| p.runs > 1));
    assert_eq!(base.files.len(), 2);
    assert_eq!(base.files[0].left, ordinary.files[0].left);
    assert!(base
        .patterns()
        .iter()
        .any(|g| g.name == "variable stride" && g.open == 1));
    let groups = base.groups();
    assert_eq!(
        groups.iter().map(|g| g.open).sum::<usize>(),
        ordinary.files[0].left.len()
    );
    assert!(
        groups
            .iter()
            .any(|g| g.name == "samples.values" && g.open == 1),
        "{groups:?}"
    );
    let f = &base.files[0];
    assert_eq!(
        f.left
            .iter()
            .filter(|&&i| f.checks[i].function == "chain")
            .count(),
        1
    );
    assert_eq!(
        f.conditional
            .iter()
            .filter(|&&i| f.checks[i].function == "chain")
            .count(),
        2
    );
    let find = |name| {
        trials
            .iter()
            .find(|t| t.note == name)
            .unwrap_or_else(|| panic!("{name} missing from {trials:?}"))
    };
    let trial = find("fill() RWS_TAKES(dest, n)");
    assert_eq!((trial.closed, trial.added, trial.net()), (1, 1, 0));
    assert_eq!(find("table.slots RWS_HAS(capacity)").net(), 1);
    assert_eq!(find("samples.values RWS_HAS(count)").net(), 1);
    // The name fits, but nothing relates the actual index to this capacity.
    assert_eq!(find("samples.values RWS_HAS(values_room)").net(), 0);
    assert_eq!(find("allocate() RWS_RETURNS(bytes)").net(), 1);
    assert!(groups.iter().any(|g| g.name == "unchecked() result"));
    assert!(!trials.iter().any(|t| t.note.contains("unchecked")));
    assert!(!trials.iter().any(|t| t.note.contains("prefix")));
    assert!(trials.windows(2).all(|pair| pair[0].net() >= pair[1].net()));
    Ok(())
}
