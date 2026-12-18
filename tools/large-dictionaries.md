# Large character dictionaries

Compact mode tries a larger dictionary when ordinary local dictionaries
are ineligible. Set `RWS_LARGE_DICTIONARIES=0` to disable this in compact
mode or `RWS_LARGE_DICTIONARIES=1` to try it in balanced mode. The writer
estimates the savings of keeping every label or only those used at least
two, four or eight times. Estimates charge packed indices and framing,
and cancel the first occurrence of each label. They approximate global
reference widths, and are made before Zstandard has seen anything.

So the estimate only chooses which dictionary to try. For the first
region of a column, the writer then makes the bytes of the region both
ways, with that dictionary and with ordinary references, compresses each
as it would be written, and keeps the dictionary only if it is smaller.
The next region that the estimate would give a dictionary gets the same
trial, with one difference: its ordinary references are compressed
against those of the first region, since a block of references holds
those around it and compact mode also matches it against earlier blocks.
What this second trial finds holds for the rest of the column, which
either goes on by the estimate or is written as ordinary references. A
trial takes about as long as writing the region does, so there are only
these two.

Words in the order of a text show why. References to them repeat in
phrases, which Zstandard takes to far less than their widths, while the
index of a dictionary stays close to its packed size. For the 991,578
words of the complete works of Shakespeare, the estimate alone kept a
dictionary for every region. That made the vector 70.9 kB (4.8%) larger
than ordinary references do when it is saved alone in compact mode, and
the shakespeare workspace of `tools/workspaces.R`, where the words are
already in the stream, 52.5 kB larger. With the trials only the first
region keeps one. Alone, the vector is then 36.8 kB (2.5%) smaller than
with ordinary references, as the dictionary also keeps the new words
apart from the references. The workspace is 3.5 kB larger than with the
switch at 0. A column of 5,500 labels in random order that repeats
itself twice goes from 2.8 times the size of its first third to 2.1
times.

Up to 16,384 labels cover each region of 65,536 rows. A short column uses
one region. Rare values follow the indices in row order. An unprofitable
first region falls back to ordinary references for the whole column.
Older readers reject streams using this experiment at the header.
