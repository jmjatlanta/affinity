# CPU affinity on Linux: what pinning a thread does, and what it doesn't

Pinning a thread to a CPU is one system call. Knowing whether it helped is harder. This article explains what CPU affinity is, how to set it, how to choose a CPU, and how to measure the effect. It also looks at the small, fast memory that makes affinity matter in the first place, the L1 cache, and at what happens when it fills up.

Every number comes from the test bench in this repository, run on a laptop. A laptop is a poor machine for this job, and [a later section](#why-a-laptop-is-a-bad-place-to-do-this) shows why.

**The short version**

- Pinning stops a thread from moving. It does not stop other threads from using its CPU. On a busy machine, a pinned thread typically lost more time to other work than a floating one (medians of 11.5% and 4.4%, though rounds varied widely and overlapped). Keeping other work off the core cut that to 0.39%, and isolating the core at boot cut it to 0.21%.
- Isolation's biggest gain was in the tail. On a busy machine, the longest interruption fell from 3.0 ms when only pinned to 91 µs with the core reserved, and 19 µs when isolated. Reserved cores saw gaps of about 0.5 ms in other runs.
- Data that outgrows the L1 data cache costs 3 to 7 times more cycles per load, and the change is a cliff, not a slope.
- Code that outgrows the L1 instruction cache slows down too, but less sharply.
- A busy hyperthread sibling halves the L1 cache you can use.
- Loading every core cut the test core's clock by about a third within two seconds.

## What affinity is

The Linux scheduler decides which CPU runs each thread, and it may move a thread at any time to balance load. A thread's *affinity mask* is the set of CPUs it is allowed to use. By default, that is all of them. *Pinning* means shrinking the mask to a single CPU.

There are three reasons to do it:

1. **Warm caches.** Each core has its own L1 cache, and usually its own L2. A thread that moves leaves its cached data behind.
2. **Placement.** CPUs are not interchangeable. Some share a core, some share a cache, and on hybrid chips some are simply slower.
3. **Repeatability.** A benchmark that runs on a different kind of core each time is not measuring one thing.

The cost is flexibility: if a pinned thread's CPU is busy, the thread waits, even when another CPU is idle.

## Know your CPU: `lscpu`

Before choosing a CPU, find out what you have. `lscpu -e` prints one line per logical CPU. This is the test laptop, a Core Ultra 7 165U, trimmed:

```
CPU NODE SOCKET CORE L1d:L1i:L2:L3 ONLINE    MAXMHZ
  0    0      0    0 8:8:2:0          yes 4900.0000
  1    0      0    0 8:8:2:0          yes 4900.0000
  2    0      0    1 12:12:3:0        yes 4900.0000
  3    0      0    1 12:12:3:0        yes 4900.0000
  4    0      0    2 0:0:0:0          yes 3800.0000
  ...
  8    0      0    6 1:0              yes 3800.0000
  ...
 12    0      0   10 64:64:8          yes 2100.0000
 13    0      0   11 66:66:8          yes 2100.0000
```

- **Same `CORE` value:** the CPUs are hyperthreads of one physical core. CPUs 0 and 1 are one core, not two.
- **Same cache ID:** the CPUs share that cache.
- **Different `MAXMHZ`:** the CPUs are different kinds of core.

So the "14 CPUs" are really three groups:

| CPUs | Type | L1 data | L1 instruction | L2 | L3 |
|---|---|---|---|---|---|
| 0–3 | 2 P-cores, 2 threads each | 48 KiB | 64 KiB | 2 MiB per core | 12 MiB, shared |
| 4–11 | 8 E-cores | 32 KiB | 64 KiB | 2 MiB per group of 4 | same 12 MiB |
| 12–13 | 2 low-power E-cores | 32 KiB | 64 KiB | 2 MiB, shared by both | none |

### Check it against sysfs

`lscpu` has trouble with this chip. Its summary says:

```
L1d cache:    352 KiB (10 instances)
```

There are 12 cores, each with its own L1d, for a total of 416 KiB. CPUs 8 and 10 are also missing their L1 columns above. The kernel's own data in sysfs shows the likely cause: cache IDs are reused between core types. CPU 0 and CPU 8 both report L1d ID 8, although each has a separate cache, and `lscpu` (util-linux 2.41.3) appears to merge them. `lscpu -C` also lists a single L1d size, 48K, which is wrong for 10 of the 12 cores.

When it matters, ask sysfs which CPUs share a cache:

```bash
grep . /sys/devices/system/cpu/cpu8/cache/index*/{level,type,size,shared_cpu_list}
```

Two other useful files are `/sys/devices/system/cpu/cpu0/topology/thread_siblings_list` and, on Intel hybrid chips, `/sys/devices/cpu_core/cpus` and `/sys/devices/cpu_atom/cpus`.

## How to set affinity

**From the shell**

```bash
taskset -c 2 ./program         # start on CPU 2
taskset -c 4-7 ./program       # any of CPUs 4 to 7
taskset -cp 1234               # show the mask of thread 1234
taskset -acp 2 1234            # change every thread of process 1234
```

**From C or C++**

```cpp
#include <sched.h>
#include <cstdio>

bool pin_this_thread(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (sched_setaffinity(0, sizeof set, &set) != 0) {   // 0 = calling thread
        perror("sched_setaffinity");
        return false;
    }
    return true;
}
```

**For a systemd service**, set `CPUAffinity=2` in the `[Service]` section.

Some details that catch people out:

- **Affinity belongs to a thread, not a process.** Pinning `main` does nothing to threads that already exist.
- **Children inherit it.** Pin first and create threads second, and every thread lands on the same CPU.
- **Check the return value.** A CPU that doesn't exist, or that a container's cpuset excludes, makes the call fail.
- **Pin before allocating and touching memory** on multi-socket machines. Memory is normally placed on the node of the CPU that first touches it. This laptop has one node, so the bench doesn't test that; `numactl` is the tool for it.

## Pinned is not isolated: `isolcpus` and friends

Affinity limits where *your* thread runs. It says nothing about anyone else's. To keep a CPU to yourself, you have to keep everything else off it.

| Tool | What it does | Needs a reboot |
|---|---|---|
| `isolcpus=2-3` | Removes the CPUs from the scheduler's load balancing. Threads arrive only by explicit affinity. | Yes |
| `nohz_full=2-3` | Stops the periodic timer tick when only one task is running, and moves RCU callbacks elsewhere. | Yes |
| `irqaffinity=0-1,4-13` | Sets the default CPUs for device interrupts. | Yes |
| cgroup v2 cpuset partition | Does what `isolcpus` does for scheduling, at run time, and can be undone. | No |

The first three are kernel boot parameters. A combined setup for the second P-core of this laptop would be:

```
isolcpus=domain,managed_irq,2-3 nohz_full=2-3 irqaffinity=0-1,4-13
```

After rebooting, `/sys/devices/system/cpu/isolated` should read `2-3`. Some points from the [kernel documentation](https://docs.kernel.org/admin-guide/kernel-parameters.html):

- **CPU 0 can't be isolated this way**, because it is the boot CPU. That is one reason to reserve the *second* P-core.
- **Isolation set at boot can't be undone** without another reboot. The documentation points to cpusets if you want to change it at run time.
- **Some interrupts can't be moved** through `/proc/irq`. The `managed_irq` flag covers these on a best-effort basis.

Isolate whole physical cores. If you isolate CPU 2 and leave CPU 3 in use, the two still share everything inside the core. And because isolated CPUs aren't load-balanced, starting four threads with the mask `2-3` won't spread them out; pin each one yourself.

The run-time version, as root:

```bash
cd /sys/fs/cgroup
echo +cpuset > cgroup.subtree_control
mkdir bench
echo 2-3 > bench/cpuset.cpus
echo isolated > bench/cpuset.cpus.partition
cat bench/cpuset.cpus.partition      # must say "isolated", not "isolated invalid (...)"
echo $$ > bench/cgroup.procs         # move this shell in, then run the program
```

> **Which results use this?** Everything below comes from a stock kernel with no isolated CPUs, except [What isolation adds](#what-isolation-adds), which uses the boot parameters above. The "reserved" results get part of the way by keeping the bench's own background load off the core, but kernel work and interrupts can still land there. The cpuset version was not measured.

## How the test bench works

The bench is one C++ program with a subcommand per experiment. A few choices matter for trusting its results.

**It reports cycles as well as nanoseconds.** A laptop's clock moves constantly, so nanoseconds alone mix up "the cache missed" and "the clock dropped". Reading the hardware cycle counters needs privileges on many systems, so the bench estimates the clock instead: it times a long chain of additions, each depending on the last, which completes one per cycle. It does this just before and after every cache sample.

**It defeats the prefetcher.** Reading an array in order hides cache misses, because the hardware guesses what comes next. The bench follows a random chain of pointers instead, where each load reveals the address of the next.

**It asks for huge pages**, so that misses in the address-translation cache (the TLB) aren't mistaken for data-cache misses.

**It interleaves.** Scheduler experiments cycle through every condition in rounds, ten for the fixed-work test and five for the others, because a single round shows only one of the placements the scheduler might have chosen. The cache, migration and ping-pong tests also repeat everything in five rounds.

## When L1 fills up: data

The test walks a buffer of a given size, one load per 64-byte line, over and over.

![Load latency against working-set size for the three core types](img/dcache-l1.svg)

| | Fits in L1d | Just too big | Ratio |
|---|---|---|---|
| P-core (48 KiB) | 5 cycles | 16 cycles | 3.2× |
| E-core (32 KiB) | 3 cycles | 20 cycles | 6.7× |
| Low-power E-core (32 KiB) | 3 cycles | 20 cycles | 6.7× |

The two E-core lines overlap: measured in cycles, they behave identically.

What stands out is how abrupt the change is. On the P-core, 48 KiB costs 5 cycles per load and 52 KiB costs 16. You might expect that a buffer 8% too big would miss 8% of the time. Instead, nearly every load misses. The walk is cyclic, and the cache tends to evict the line used longest ago, which is exactly the line needed soonest. Real programs with less regular access will see a gentler slope.

The P-core has the bigger L1, but the E-core's is quicker: 3 cycles at 3.8 GHz (0.8 ns) beats 5 cycles at 4.9 GHz (1.0 ns). For a small enough working set, this one access pattern runs *faster* on the "efficiency" core. That is a statement about load latency only, not about the cores in general.

Beyond L1, the rest of the hierarchy appears:

![Latency from L1 to main memory](img/dcache-full.svg)

The low-power cores have no L3, so they go straight from L2 to memory once the data outgrows 2 MiB: from about 10 ns to about 200 ns or more. Read the right-hand side for its shape rather than its exact values, since those points varied between runs.

## When L1 fills up: instructions

Instructions have their own L1 cache. To fill it, the bench generates machine code of a chosen size at run time and executes it.

The simplest version is a straight run of NOP instructions in a loop:

![Cost per instruction against code size, straight-line code](img/icache-cores.svg)

All three core types sustain six instructions per cycle up to 64 KiB, then drop to about four. That is a loss of a third, much gentler than the data-cache cliff, because straight-line code is easy to prefetch: the processor can fetch the next lines before it needs them.

Real code jumps around. The second version puts one jump in each 64-byte line and visits the lines in random order:

![Cost per block against code size, with a control](img/icache-l1.svg)

On the P-core, the cost goes from about 2 cycles per block at 64 KiB to 4 at 128 KiB.

But this test has a possible flaw. More code also means more jumps, and the branch predictor has limited capacity too, so which one ran out? The orange line is a control. It executes the same number of jumps packed into a quarter of the space, so at the 128 KiB mark its code is only 32 KiB. It stays at 2 cycles, so on the P-core the step at 64 KiB is caused by the *size* of the code.

On the E-cores, the control isn't flat: it starts to rise just past 1,024 jumps, which happens to be the same point at which the 64-byte version fills the cache. There the jump test mixes two effects, and the straight-line test is the one to trust.

The gradual rise between 12 and 32 KiB on the P-core appears in both lines, so it isn't an L1 capacity effect. Other front-end structures are the likely cause, but this bench can't tell which.

**What this means in practice:** 64 KiB of *hot* code is a lot for a small loop, and not much for a large program that touches many functions per request. Heavy inlining and template expansion spend the same budget.

## Sharing L1 with a hyperthread

Two hyperthreads on one core share its L1 caches. Here a second thread runs the same test on its own buffer, first on the sibling (CPU 1), then on the other P-core (CPU 2):

![Pointer chase with a busy sibling](img/dcache-smt.svg)

With a busy sibling, the cliff moves from 48 KiB to 24 KiB. At 32 KiB, a load costs 16 cycles instead of 5, though the thread under test hasn't changed at all. The same load on a different core has no effect.

The instruction cache behaves the same way, with the step moving from 64 to 32 KiB:

![Generated code with a busy sibling](img/icache-smt.svg)

Here the sibling costs something even when everything fits, because the two threads also take turns using the core's fetch hardware.

This is why "pin to CPU 2" is incomplete advice. **Reserve CPU 2's sibling as well.**

## What a move costs

The bench warms a 32 KiB buffer on CPU 0, moves the thread, and times the first pass over the buffer:

![Time for the first pass after migration](img/migrate.svg)

| Moved to | 1st pass | 2nd pass | 10th pass |
|---|---|---|---|
| Nowhere (control) | 0.6 µs | 0.5 µs | 0.5 µs |
| SMT sibling | 3.0 µs | 0.5 µs | 0.5 µs |
| Other P-core | 11.0 µs | 2.0 µs | 1.9 µs |
| E-core | 12.1 µs | 2.8 µs | 2.1 µs |
| Low-power E-core | 77.4 µs | 3.7 µs | 2.9 µs |

Several costs are mixed here. On a different core, the first pass pays to refill the cache. That can't explain the SMT sibling, which shares the same L1 yet took 3.0 µs against 0.6 µs for staying put, so part of the first-pass cost comes from the move itself. This test can't say which part of the move is responsible. On the other cores, the later passes are still slow because the new core was idle and its clock hasn't ramped up yet, which is why an identical P-core still takes 1.9 µs on the tenth pass. The first-pass figures are the least repeatable: an earlier run measured 6.6 µs for the other P-core and 50 µs for the low-power core.

Moving is cheap in absolute terms: microseconds for an L1-sized working set. With 1 MiB of data, the first pass costs 203 µs on the other P-core instead of 55 µs, and 2.4 ms on a low-power core. A move every second is lost in the noise. Thousands per second, or one in the middle of a latency-critical request, are not.

## Placing threads that talk to each other

For cooperating threads, *which* CPUs you pick matters as much as pinning them. This is the time for one cache line to go from one CPU to another and back:

![Round-trip time between every pair of CPUs](img/pingpong.svg)

| Pair | Typical round trip |
|---|---|
| Hyperthreads of one core | 30–31 ns |
| The two P-cores | 68–69 ns |
| P-core and E-core | 71–95 ns |
| Two E-cores in different groups of 4 | 70–90 ns |
| Two E-cores in the same group | 106–116 ns |
| P-core and low-power E-core | 177–187 ns |
| E-core and low-power E-core | 356–358 ns |
| The two low-power E-cores | 388 ns |

Each figure is a pair's median, and the ranges cover all pairs of that kind. From best to worst is nearly a factor of thirteen.

Sharing an L2 didn't help: two E-cores in the same group were *slower* than two in different groups. Don't lean on that ordering, though. An earlier version of the test, which used a single cache line per pair, measured about 110 ns for both. The time depends on which line is used, so the bench now spreads its samples over many. Individual pairs still vary: the middle 80% of samples for the two low-power cores ran from 218 to 429 ns.

There is a tension here. Siblings communicate fastest but halve each other's L1. Put two threads on one core if they exchange small messages constantly, and on separate cores if each has a working set of its own.

## Does pinning help?

Now the main question. The bench runs a fixed piece of work, a 32 KiB pointer chase, 200 times per condition. "Busy" adds 14 background threads doing vector arithmetic, one per CPU. The pinned thread uses CPU 2, except in the two rows that name another CPU. "Reserved" keeps the background threads off CPUs 2 and 3, the whole physical core.

![Run times under each condition](img/placement.svg)

| Condition | Median | 95th percentile |
|---|---|---|
| Idle, floating | 15.8 ms | 15.9 ms |
| Idle, pinned to P-core | 15.8 ms | 15.9 ms |
| Idle, pinned to E-core | 12.4 ms | 12.6 ms |
| Idle, pinned to low-power E-core | 24.3 ms | 24.9 ms |
| Busy, floating | 27.7 ms | 45.5 ms |
| Busy, pinned | 23.0 ms | 45.7 ms |
| **Busy, pinned and reserved** | **16.8 ms** | **17.0 ms** |

**On an idle machine, pinning made no difference here.** The scheduler left the floating thread on a fast core. That isn't guaranteed: in an earlier run, one round in five had a stretch at about 23.5 ms, the speed of a low-power core, and the latency test below caught the same thing. Pinning rules that out.

**On a busy machine, pinning alone didn't fix anything.** The pinned median was lower this time, but an earlier run had the two about level, and the slow runs were equally slow. From round to round, the floating median ranged from 15 to 43 ms and the pinned one from 22 to 43 ms. Reserving the core is what helped: every round came in at 16.8 or 16.9 ms. The remaining gap to the idle result fits the lower clock when the whole chip is working.

A second experiment shows why. A thread spins reading the clock and records every gap longer than a microsecond, that is, every time something else had the CPU:

| Condition | Time lost (median) | Time lost (worst round) | Longest gap |
|---|---|---|---|
| Idle, floating | 0.38% | 0.45% | 0.54 ms |
| Idle, pinned | 0.36% | 0.37% | 0.54 ms |
| Busy, floating | 4.4% | 12% | 5.0 ms |
| Busy, pinned | **11.5%** | **18%** | 3.0 ms |
| Busy, pinned and reserved | 0.39% | 0.53% | 0.09 ms |

On a busy machine, the pinned thread lost *more* time than the floating one. When a background thread lands on its CPU, a floating thread can escape to another, and a pinned one has to share. The gaps cluster at 3 ms, which looks like the scheduler handing out whole time slices. The exact percentages depend on where the background threads land: an earlier run measured 22% pinned and 7% floating.

Even the best rows show about 1,700 to 1,900 short interruptions per second. This kernel's timer ticks 1,000 times per second, which would account for a good part of them. That is what `nohz_full` is meant to reduce.

### What one operation sees

Totals hide the rare bad case, so a third experiment times every operation separately. One operation is 384 dependent loads from L1, and each condition gets 1.6 million of them in each of five rounds. Percentiles are the median over rounds; the maximum is the worst of all rounds.

| Condition | P50 | P99 | P99.9 | Max |
|---|---|---|---|---|
| Idle, floating | 0.398 µs | 0.400 µs | 0.842 µs | 700 µs |
| Idle, pinned | 0.398 µs | 0.400 µs | 0.638 µs | 537 µs |
| Busy, floating | 0.594 µs | 0.772 µs | 2.653 µs | 3,007 µs |
| Busy, pinned | 0.595 µs | 0.812 µs | 2.691 µs | 3,009 µs |
| **Busy, pinned and reserved** | **0.433 µs** | **0.444 µs** | **1.505 µs** | **11 µs** |

**Pinning alone didn't improve the busy case at any percentile.** Reserving the core did, at all of them.

**Even P99.9 misses the worst problem.** The pinned thread on a busy machine was preempted 51 to 171 times per round, roughly once in 10,000 operations or less. Those 3 ms waits, thousands of times longer than the operation itself, show up only in the maximum.

In one of the five idle rounds, the floating thread's median was 0.559 µs instead of 0.398. That is the speed of a low-power core (0.561 µs when pinned there), and it is the risk that pinning removes.

## What isolation adds

For this section the laptop was rebooted with the boot parameters shown earlier, which isolate CPUs 2 and 3, and the same three experiments were run again. "Isolated" is a thread pinned to CPU 2 on that boot. The busy load starts one thread per CPU it may use, and it may no longer use CPUs 2 and 3, so it is 12 threads instead of 14.

Interruptions seen by the spinning thread:

| Condition | Gaps per second | Time lost (median) | Time lost (worst round) | Longest gap |
|---|---|---|---|---|
| Idle, pinned, stock kernel | 1,726 | 0.36% | 0.37% | 543 µs |
| **Idle, isolated** | 1,272 | 0.35% | 0.37% | **29 µs** |
| Busy, pinned, stock kernel | 1,730 | 11.5% | 18% | 3,024 µs |
| Busy, pinned and reserved, stock kernel | 1,926 | 0.39% | 0.53% | 91 µs |
| **Busy, isolated** | 973 | **0.21%** | **0.22%** | **19 µs** |

Time for the fixed piece of work:

| Condition | Median | 95th percentile | Times preempted, 200 runs |
|---|---|---|---|
| Busy, pinned, stock kernel | 23.0 ms | 45.7 ms | 672 |
| Busy, pinned and reserved, stock kernel | 16.8 ms | 17.0 ms | 0 |
| **Busy, isolated** | **16.6 ms** | **16.7 ms** | **0** |

Time for one operation:

| Condition | P50 | P99 | P99.9 | Max |
|---|---|---|---|---|
| Idle, pinned, stock kernel | 0.398 µs | 0.400 µs | 0.638 µs | 537 µs |
| **Idle, isolated** | 0.398 µs | 0.400 µs | **0.403 µs** | **5 µs** |
| Busy, pinned, stock kernel | 0.595 µs | 0.812 µs | 2.691 µs | 3,009 µs |
| Busy, pinned and reserved, stock kernel | 0.433 µs | 0.444 µs | 1.505 µs | 11 µs |
| **Busy, isolated** | **0.424 µs** | **0.434 µs** | **0.516 µs** | **8 µs** |

**For throughput, isolation did about what reserving the core did.** The difference is that nobody had to cooperate. The "reserved" rows work only because the bench keeps its own load away. With isolation, ordinary programs stay off the core by default.

**The gain is in the tail.** At P50 and P99, isolation was about level with a reserved core. At P99.9 it was nearly three times better on a busy machine. The longest gap fell to 29 µs or less, from about 540 µs idle and 3 ms busy on the stock kernel. A reserved core without isolation did well this time, at 91 µs, but an earlier run saw a gap of 530 µs under the same condition.

**On an idle machine, the total time lost didn't change.** That was a surprise, because the timer tick really did stop: CPU 2 took 38 timer interrupts during the whole jitter test, while CPU 0 took 106,475. So what were the 1,300 gaps per second that remained?

They were heat management. In a separate, earlier run that sampled `/proc/interrupts` every second, CPU 2 received about 1,300 *thermal event* interrupts per second while the pinned thread spun on an idle machine, and 1,000 to 1,200 on a busy one. The thread's gaps matched: about 1,340 and 1,100 per second. The kernel's throttle counters rose along with them. No boot parameter used here stops those interrupts. The rate also depends on conditions: on the stock kernel, the [thermal test](#why-a-laptop-is-a-bad-place-to-do-this) logged no throttle events while its thread ran alone.

Comparing two boots has risks, so CPU 0, on the P-core that wasn't isolated, was tested on the same boot as a control. It behaved like the stock kernel: pinned on a busy machine, it lost 23% of its time, with gaps up to 5.0 ms. On an idle machine it saw about 900 more gaps per second than the isolated CPU, close to the 1,000 per second that the tick would add.

Two more things to know:

- **`irqaffinity` is only a default.** After the reboot, some device interrupts were still assigned to the isolated CPUs. Check with `grep . /proc/irq/*/effective_affinity_list`, and look up the names in `/proc/interrupts`. On this laptop they were:

  | Interrupt | Device | Assigned to |
  |---|---|---|
  | `iwlwifi:queue_3` | Wi-Fi | CPU 2 |
  | `iwlwifi:queue_4` | Wi-Fi | CPU 3 |
  | `nvme0q3` | SSD | CPU 2 |
  | `nvme0q4` | SSD | CPU 3 |

  They were quiet during the jitter test, with at most five interrupts each on the isolated CPUs. An earlier run saw 70 from `iwlwifi:queue_4`.

  Each Wi-Fi queue also has a kernel thread on the same CPU, with a name starting `irq/197-iwlwifi` or `irq/198-iwlwifi` here. The numbers can differ on another machine.

- **It has a price.** Two of the 14 CPUs, half of the P-cores, are out of reach for every program that doesn't ask for them by number.

## Why a laptop is a bad place to do this

The bench pins a thread to CPU 0 and records its clock for 25 seconds alone, 25 seconds with every other CPU busy, and 25 seconds alone again:

![Clock and temperature over time](img/thermal.svg)

| Phase | Clock at the end | Peak temperature | Throttle events logged |
|---|---|---|---|
| Alone | 4.89 GHz | 92 °C | 0 |
| All CPUs busy | 3.22 GHz | 101 °C | about 42,000 |
| Alone again | 4.89 GHz | 100 °C | about 4,700 |

The pinned thread did nothing different, yet it lost **34% of its speed** because of work on *other* cores. The chip passed 100 °C within the first half-second sample. Not all of the drop is necessarily heat, since chips also lower their top clock as more cores wake up, but the kernel's throttle counter leaves no doubt that heat was involved.

Affinity can't protect you from this. Every core shares one power budget and one small cooler. The specific problems are:

- **Heat throttling.** Speed depends on what ran a minute ago. The third phase was still logging throttle events after the load had stopped, and the package was still at 89 °C 25 seconds later. Test B can look slower than test A only because it ran second.
- **Aggressive power management.** Idle cores drop to 400 MHz and need time to speed up, as the migration test showed. Battery power and power profiles change the results again.
- **Turbo.** The advertised 4.9 GHz is a best case for lightly loaded chips, not a constant.
- **Hybrid cores.** An unpinned benchmark may be timing any of three different processors.
- **Few cores to spare.** Reserving one P-core here gives away half of them.
- **Background activity.** Wi-Fi, the desktop, and firmware all interrupt, and firmware interrupts can't be controlled from Linux.

It isn't useless. Cache sizes and latencies *in cycles* were steady, because they don't depend on the clock, and L1 and L2 run at core speed. Relative comparisons hold up if you interleave them. What a laptop can't give you is trustworthy absolute throughput, long sustained runs, or worst-case latency figures.

If a laptop is what you have:

1. Plug it in, close everything, and raise it off the desk.
2. Pin the benchmark, and state which kind of core it used.
3. Let it cool to the same temperature before each test. `scripts/run_all.sh` waits for 55 °C, but for no more than 25 seconds in total over the whole suite, so later tests start warmer.
4. Interleave the variants you're comparing instead of running all of A and then all of B.
5. Report cycles as well as time, and medians and percentiles instead of averages.
6. Watch `/sys/devices/system/cpu/cpu*/thermal_throttle/package_throttle_count`. If it rises during a run, the timings are suspect.
7. Consider turning turbo off, with `echo 1 | sudo tee /sys/devices/system/cpu/intel_pstate/no_turbo`. Everything gets slower and much more repeatable. Turbo was left **on** for the results here.

## When to use affinity

**Worth it:** benchmarks; low-latency or real-time threads on cores you have reserved; busy-polling threads; pairs of threads that communicate constantly; keeping work and memory on the same NUMA node; hybrid chips where the core type matters.

**Usually not:** general applications on shared machines. The scheduler sees the whole system and your program doesn't. A hard-coded CPU number is also a bug waiting for different hardware.

A middle option is to use a mask of several CPUs. `taskset -c 0-3` keeps a program on this laptop's P-cores and still lets the scheduler dodge a busy one.

If you remember one thing: **affinity controls where your thread may run, and isolation controls who else may run there.** For predictable performance you generally need both.

## Limits of these results

- One laptop, one kernel version (7.0.0-48-generic), and one full run of the suite, plus one run of the three scheduler experiments with isolated CPUs. Expect different figures elsewhere, and some variation on the same machine. Where the text mentions an earlier run, that was the same laptop with an earlier version of the bench.
- No hardware performance counters. Cache misses are inferred from timing, not counted. With access, `perf stat -e L1-dcache-load-misses,L1-icache-load-misses` would check it directly.
- `isolcpus`, `nohz_full` and `irqaffinity` were tested together, so their effects can't be fully separated. The stock and isolated results come from different boots. Cpuset partitions are described but not measured.
- The workloads are synthetic. Pointer chasing and generated NOPs show the limits of the hardware, not what a typical program will experience.

To run it yourself, see the [README](../README.md).
