# Hardware counter analysis

A fast number without a mechanism is luck. Hardware counters let you explain
*why* the ladder is fast (and where the tail comes from), which is what
demonstrates you understand the machine rather than having stumbled into a good
result.

## Linux — `perf`

Run the benchmark pinned to the isolated core and attribute the hot path:

```bash
perf stat -e cycles,instructions,\
L1-dcache-loads,L1-dcache-load-misses,\
LLC-loads,LLC-load-misses,\
branch-instructions,branch-misses,\
dTLB-loads,dTLB-load-misses \
  -C 4 taskset -c 4 ./build/lob_bench

# Where are the cycles actually spent?
perf record -e cycles:pp -C 4 taskset -c 4 ./build/lob_bench
perf report --stdio | head -40
```

What to look for and report, per operation type:

| Counter            | What it tells you                                             |
|--------------------|---------------------------------------------------------------|
| IPC                | how well the pipeline is fed on the hot path                  |
| L1d miss rate      | ladder hot region should be a few cache lines (adds/cancels)  |
| LLC miss rate      | cache-cold sweeps / cold arena pages show up here             |
| branch-miss rate   | the sweep's early-exit branch and the crossing test           |
| dTLB miss rate     | the huge-page win: 2 MB pages vs 4 KB collapse this by ~10-30x |

Example claim you can then defend: *"0.9% L1d miss rate because the ladder's hot
region is ~3 cache lines and the intrusive list avoids the second dereference a
node-based queue would cost; dTLB misses fall ~30x with 2 MB pages."* Compare the
same counters for the `std::map` baseline to show the tree's pointer-chasing as a
higher L1d/LLC miss rate.

## Apple Silicon (this dev host) — Instruments / kperf

`perf` doesn't exist on macOS and the PMU (`PMCR0`/`PMC*`) traps from user space,
so cycle-accurate counts require the `kperf`/`kpc` private framework and root.
Two practical options:

- **Instruments** → *CPU Counters* template: run `lob_bench`, add L1D/L2 cache
  refill and TLB events from the M-series event list, and read per-symbol.
- **`kpc`/`kperf`** (root): the standard Dougall-Johnson `kpc_get_thread_counters`
  approach reads the M1/M2 cycle + instruction counters directly; wire it behind
  a `LOB_USE_KPERF` build flag if you want in-process IPC on this host.

Because the userspace timer here is 24 MHz (~41.7 ns), the sub-40 ns *median*
service time is best read from the throughput phase `[B]` (amortized over
millions of ops), while the tail phase `[D]` resolves the microsecond-scale OS
jitter. Run the `perf` path above on an x86 Linux box for the true sub-ns latency
histogram — the harness auto-selects the `rdtscp` timer there.
