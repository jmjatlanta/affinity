# CPU affinity test bench

A small C++ bench that measures what CPU affinity does on Linux, and what happens when the L1 data and instruction caches fill up.

**Read the article: [CPU affinity on Linux: what pinning a thread does, and what it doesn't](docs/article.md)**

![Load latency against working-set size](docs/img/dcache-l1.svg)

## Run it

Needs x86-64 Linux, CMake 3.16+ and a C++20 compiler. Python 3 draws the charts, using only its standard library. No root required.

```bash
cmake -S . -B build && cmake --build build
ctest --test-dir build                              # check the bench itself
scripts/run_all.sh                                  # just under 10 minutes, writes results/latest
python3 scripts/plot.py results/latest docs/img     # overwrites the article's charts
```

Tests run one at a time on purpose, since they would disturb each other. Plug the laptop in and leave it alone while they run.

The default CPU numbers suit a Core Ultra 7 165U. For another machine, look at `lscpu -e` and set your own:

```bash
P=0 SIBLING=1 P2=2 P2_CPUS=2-3 E=4 LP=5 scripts/run_all.sh
```

`P` and `SIBLING` are two threads of one core, `P2` is another core and `P2_CPUS` all of its threads. `E` and `LP` are any other CPUs you want to compare; every value must be a CPU that exists.

## Tests

| Command | Question |
|---|---|
| `dcache` | What does a load cost as the data outgrows each cache? |
| `icache` | What does running code cost as it outgrows L1i? |
| `pingpong` | How long does a cache line take to travel between two CPUs and back? |
| `migrate` | What do the first passes cost after moving to another CPU? |
| `placement` | Does fixed work finish sooner floating, pinned, or pinned to a reserved core? |
| `latency` | How long does one operation (384 dependent loads from L1) take under the same conditions: P50, P99, P99.9 and max? |
| `jitter` | How often, and for how long, is a spinning thread interrupted? |
| `thermal` | What happens to a pinned core's clock when the others get busy? |

Each prints CSV. For example, `build/affinity-bench dcache --cpu 0 --partner 1` measures CPU 0 while CPU 1 runs the same load. Run `build/affinity-bench` with no arguments for all options.

## Trying real isolation

Most of the published results use a stock kernel. The article's [isolation section](docs/article.md#what-isolation-adds) uses `isolcpus=domain,managed_irq,2-3 nohz_full=2-3 irqaffinity=0-1,4-13`. To try it, boot with those parameters ([steps and undo](docs/isolation-setup.md)), then:

```bash
cat /sys/devices/system/cpu/isolated       # expect 2-3
build/affinity-bench jitter --cpu 2
```

Isolated CPUs drop out of the default affinity mask, so the background load stays off them by itself. Compare `busy/pinned` with the published results, [stock](results/core-ultra-7-165u/jitter.csv) and [isolated](results/core-ultra-7-165u-isolated/jitter.csv).

## Layout

- `src/`: the bench
- `scripts/`: the runner and the chart generator
- `results/core-ultra-7-165u/`: raw data behind the article, with system details and a summary
- `results/core-ultra-7-165u-isolated/`: the same for CPUs 2-3 isolated; the `-cpu0` files are the control on a CPU that wasn't isolated
- `docs/`: the article and its charts

## License

[MIT](LICENSE)
