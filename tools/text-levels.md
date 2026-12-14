# Higher Zstandard levels on text and code

For [#201](https://github.com/kevinushey/rws/issues/201), compare the
existing trials with one extra candidate per eligible block. Each writer
keeps stored bytes and levels 1 and 6 in the competition. The extra
candidate is level 15, level 19, or level 15 with the btopt strategy and
searchLog 4. All four writers include mixed buffers of at least 4 KiB
and exclude direct atomic payloads. This isolates the effect of the
level even on the revision before #200.

For shuffled identifiers level 15 saves 26% at 15 times the save time.
Level 19 saves less than another 0.4% of those bytes. For ordered
identifiers it saves another 23%, at twice the cost of level 15. The
explicit strategy has no consistent advantage. The numeric control
is byte-identical. Keep these settings experimental.

## Reproduce

From the repository root, with bench installed, build the measurement
package in a temporary directory. The patch targets the measured revision.
It has no effect on a normal installation.

```sh
set -eu
work=$(mktemp -d)
mkdir "$work/src" "$work/lib"
git archive e1c4fac1616bc524e4dfbb234386503648a92fed | tar -x -C "$work/src"
patch -d "$work/src" -p1 < tools/text-levels.patch
R CMD INSTALL --library="$work/lib" "$work/src"
for object in shuffled ordered repeated timestamps news code tools records numeric raw
do
  for level in 6 15 btopt 19
  do
    /usr/bin/time -l Rscript --vanilla tools/text-levels.R "$work/lib" "$object" "$level"
  done
done
```

Use `/usr/bin/time -v` on Linux, where maximum resident size is in KiB.
The last three columns from R are file bytes and median milliseconds
for three writes and five reads on a warm file cache. Each process
constructs one object, makes a level 6 reference, and checks the output
against that reference or the original object. The peak includes R,
the object, the reference and validation, so small differences in memory
or time should be treated as noise.

## Measurements

R 4.6.1 on Apple silicon, bundled Zstandard 1.6.0. Each cell gives
**bytes / save ms / read ms / peak MiB** for the complete process.

| Object | Through 6 | Add 15 | Add btopt | Add 19 |
| --- | ---: | ---: | ---: | ---: |
| shuffled | 3,565,534 / 129.1 / 136.6 / 322.8 | 2,621,466 / 1956.3 / 136.1 / 324.5 | 2,620,969 / 1962.6 / 152.4 / 328.1 | 2,611,781 / 3405.7 / 152.8 / 326.2 |
| ordered | 518,770 / 95.6 / 44.8 / 319.8 | 216,059 / 547.3 / 43.9 / 323.3 | 216,059 / 556.4 / 43.8 / 323.4 | 165,499 / 1196.9 / 44.8 / 321.6 |
| repeated | 3,528,404 / 88.5 / 115.3 / 215.0 | 3,352,475 / 905.4 / 110.3 / 219.0 | 3,353,070 / 811.6 / 115.9 / 218.5 | 3,340,244 / 1443.1 / 113.0 / 217.9 |
| timestamps | 1,926,521 / 83.0 / 52.4 / 327.6 | 1,586,559 / 515.3 / 53.3 / 330.2 | 1,586,543 / 475.9 / 56.0 / 331.5 | 1,561,856 / 1178.6 / 54.3 / 332.8 |
| news | 590,000 / 19.5 / 3.4 / 96.1 | 553,638 / 147.7 / 3.5 / 98.8 | 553,900 / 144.2 / 3.5 / 104.0 | 548,805 / 237.5 / 3.5 / 101.5 |
| code | 1,006,350 / 36.0 / 10.0 / 312.2 | 928,659 / 327.3 / 11.5 / 317.6 | 930,942 / 278.9 / 10.2 / 313.1 | 921,456 / 520.3 / 10.6 / 320.3 |
| tools | 1,913,571 / 240.2 / 35.6 / 306.4 | 1,747,119 / 1627.9 / 35.0 / 306.4 | 1,781,686 / 1456.3 / 35.8 / 310.6 | 1,647,699 / 3628.8 / 37.4 / 306.3 |
| records | 1,693,193 / 69.0 / 15.7 / 210.5 | 1,474,235 / 687.0 / 15.6 / 213.8 | 1,481,695 / 576.4 / 16.2 / 213.3 | 1,454,994 / 1398.5 / 16.7 / 216.2 |
| numeric | 4,137,555 / 26.7 / 2.1 / 120.0 | 4,137,555 / 26.8 / 2.2 / 118.3 | 4,137,555 / 26.9 / 2.1 / 117.8 | 4,137,555 / 27.5 / 2.2 / 121.5 |
| raw | 57,731 / 1.8 / 0.6 / 100.1 | 57,731 / 2.0 / 0.6 / 97.2 | 57,731 / 1.6 / 0.6 / 100.7 | 57,731 / 1.6 / 0.6 / 97.6 |
