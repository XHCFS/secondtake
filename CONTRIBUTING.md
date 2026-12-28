# Contributing

Bug reports and questions are welcome as [issues](https://github.com/XHCFS/secondtake/issues). A recording that breaks something is the most useful thing you can send, best as a link and a crop.

## Set up

```sh
git clone https://github.com/XHCFS/secondtake && cd secondtake
python -m venv .venv && . .venv/bin/activate
pip install -e ".[test,docs]"
pytest
make -C codec check      # address and undefined behaviour sanitizers, a few minutes
mkdocs serve
```

After a change in `codec` or `_nbc.pyx` run the `pip install` line again.

## Rules

- **The five files `nbc.c`, `nbl.c`, `nbl.h`, `rans.h` and `nbc_cli.c` do not change within version 0.1.** They are the program that was run on the test recordings, and the published result is about them. Changes go into the next version.
- A change of a format needs `FORMAT.md`, the C library, the tests and the changelog in one pull request.
- A change of the lossy encoder needs a new run of [CaVaBench](https://github.com/XHCFS/cavabench) before the guarantee can be repeated. Tune on its tuning and validation recordings, never on the test half.
- Examples in the README and the docs are run by the tests, as printed.
- Commits have one line, `component: what it does`.

The names of the tool, the benchmark and the owner are in the file `NAMES`, and `./rename.sh` changes them everywhere.

Everyone here follows the [code of conduct](CODE_OF_CONDUCT.md).
