# Large character dictionaries

Compact mode tries a larger dictionary when ordinary local dictionaries are
ineligible, one for each region of the column. Set
`RWS_LARGE_DICTIONARIES=0` to disable these in compact mode or
`RWS_LARGE_DICTIONARIES=1` to try them in balanced mode.

A column of a data frame can take a [coded
dictionary](contexts.md#more-labels) instead, which `RWS_CONTEXTS` controls.
The writer decides that first, and can make one more trial of the first
region for it than those below.

For its own dictionaries, the writer estimates the savings of keeping every
label or only those used at least two, four or eight times. Estimates charge
packed indices and framing, and cancel the first occurrence of each label.
They approximate global reference widths, and are made before Zstandard has
seen anything.

The writer counts all four thresholds in one pass over the table. If
the estimated saving after framing is under another 32 bytes it skips
the trial. This avoids compressing many new strings twice for a few
bytes of estimated savings on their references. For the first region
of a column, the writer then makes the bytes of the region both
ways, with that dictionary and with ordinary references, compresses
each, and keeps the dictionary only if it is smaller. This trial is a
closer estimate, and still not the size that is written. It compresses a
block of text in one or two ways where the writer keeps the smallest of
several, counts a string that fills a block at its length, and allows
32 bytes for the framing of a dictionary.
The next region that the estimate would give a dictionary gets the same
trial, with one difference: the first block of its ordinary references
is compressed against the last block of those of the first trial. A
block of references holds those around it, and compact mode also matches
it against earlier blocks, so a region written as ordinary references
gives a good deal to the next. What this second trial finds holds for
the rest of the column, which either goes on by the estimate or is
written as ordinary references. A trial takes about as long as writing
the region does, so there are only these two.

The references of the first trial are a model in that second trial. They
are never written, since the first region has its dictionary by then,
and regions without a dictionary or a long string may lie between the
two. The verdict is for the regions after the second one, each of which
does follow ordinary references. The second region itself does not, and
is the one that can be written the wrong way. For a region of 65,536
rows over 5,500 labels in random order that repeats itself, that costs
17.6 kB (7.7%) when the column ends there. Deciding for that region
alone would cost 94 kB (38%) with one more repeat, and 320 kB with
three. The same holds with a region of other strings or a string of
2 MiB after the first region.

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
apart from the references. The workspace is 2.7 kB larger than with the
switch at 0. A column of 5,500 labels in random order that repeats
itself twice goes from 2.8 times the size of its first third to 2.1
times.

The trials see one column. The index of a dictionary is a block of
packed integers, and it used to cut the text after it off from the text
before it, which a [text prefix](text-prefixes.md#blocks-with-a-filter)
would have matched. In the github_events workspace a dictionary that
saved 2.1 kB on its own column made a later list 64.7 kB larger
([#432](https://github.com/kevinushey/rws/issues/432)). A prefix now
reaches past the index, and large dictionaries make that workspace
10.4 kB smaller where they made it 60.7 kB larger.

Up to 16,384 labels cover each region of 65,536 rows. A short column uses
one region. Rare values follow the indices in row order. An unprofitable
first region falls back to ordinary references for the whole column.
A file with such a dictionary sets feature bit 4, so that a reader
without support for it stops at the header.
