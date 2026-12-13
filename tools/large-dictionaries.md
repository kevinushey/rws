# Large character dictionaries

Set `RWS_LARGE_DICTIONARIES=1` for compressed writes to try a larger
dictionary when ordinary local dictionaries are ineligible. The writer
estimates the savings of keeping every label or only those used at least
two, four or eight times. Estimates charge packed indices and framing,
and cancel the first occurrence of each label. They approximate global
reference widths and cannot predict every gain from Zstandard.

Up to 16,384 labels cover each region of 65,536 rows. A short column uses
one region. Rare values follow the indices in row order. An unprofitable
first region falls back to ordinary references for the whole column.
Older readers reject streams using this experiment at the header.
