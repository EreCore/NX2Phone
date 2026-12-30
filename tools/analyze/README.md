<!-- SPDX-License-Identifier: GPL-2.0-or-later
     Explain how to analyze diagnostic folders on the PC.
     Project maintainer: EreCore (Dean Schroeder)
-->
# Reading the diagnosis on the PC

`why.py <run>` says for each program of a run why it ended. `nx2p-analyze.py` checks a whole diagnosis folder. Both need
Python 3.11 or newer and nothing else, and they never change what they read. The source can be the memory card,
`NX2Diagnostics`, `NX2Phone` in it, or a single `run-…` folder.

~~~sh
python3 tools/analyze/why.py /media/sd/NX2Diagnostics/NX2Phone/run-0012-S5-1a2b3c4d
python3 tools/analyze/nx2p-analyze.py /media/sd/NX2Diagnostics/NX2Phone --write build-host/report
python3 tools/analyze/nx2p-analyze.py build-sim/probes/scratch-s0 --json
python3 tools/analyze/nx2p-analyze.py build-host/diag/scratch-log-crash --elf build-host/diag/test_log --details
python3 tools/analyze/test_analyze.py
~~~

The short form has every error and all S0X results. `--details` adds measurements, decisions, open steps, warnings and the
ten slowest steps. `--run 12` picks run 0012. `--write` makes `ANALYSIS.md` and `ANALYSIS.json` outside of the folder that is
read. Exit status 0 means that it was read, 2 an error in input or output. What was found is in `checks`, `issues` and
`counts` of each run; `clean` says how the run ended, `seconds` is the last time in the log.

* Lines are compared by number and contents, so copies in the files of the parts do not count twice. Crash reports have a
  format of their own. If `master.log` is missing, the files of the parts take its place. Unknown lines are reported.
* The black box has two areas of 65536 bytes. The latest state counts whose run, head, lengths and FNV-1a checksum are right.
  Samples are lower limits. `peaks` keeps real peaks and the largest of both samples apart.
* `errnos` counts errors for each system call or phase. The log may contain tests that are meant to fail and repetitions that
  worked, so a hit has to be looked at in its context.
* The table of decisions compares with the limits of the first measurement. Missing data stays open.
* `--elf` takes local ELF files. Only a single match with the same embedded build id is given to `llvm-symbolizer`. Otherwise the
  addresses stay as they are.
* The tests make their logs from `build-host` and only change temporary copies.
