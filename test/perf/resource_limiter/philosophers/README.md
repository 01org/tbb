# Overview of philosophers

The `philosophers` performance benchmark checks how well resource limiting shares five resources among five nodes arranged in a ring, where each node needs the two resources it shares with its neighbours. It is the dining philosophers problem: five philosophers sit around a table with a chopstick between each pair of neighbours, and a philosopher needs both of their chopsticks to eat. It builds the same table with two implementations of resource limiting, a join-based emulation and `resource_limiter` with `resource_limited_node`, and delivers plates to each one at the fastest rate the table can sustain. Both variants run one after the other in a single executable.

Unlike in [offset_puts](../offset_puts/README.md) and [pipeline](../pipeline/README.md), every node needs two resources, and every resource is shared by two nodes.

## The table

Five chopsticks have a single instance each. Philosopher *i* eats with chopstick *i* on their left and chopstick *(i + 1) mod 5* on their right:

| Philosopher | Left chopstick | Right chopstick | Shares a chopstick with |
|---|---|---|---|
| Archimedes | 0 | 1 | Euclid (0) and Bakunin (1) |
| Bakunin | 1 | 2 | Archimedes (1) and Confucius (2) |
| Confucius | 2 | 3 | Bakunin (2) and Democritus (3) |
| Democritus | 3 | 4 | Confucius (3) and Euclid (4) |
| Euclid | 4 | 0 | Democritus (4) and Archimedes (0) |

The messages are plates, numbered by round. Each philosopher is an eat node, which is serial (concurrency 1). Its body holds both of the philosopher's chopsticks and busy-waits for 10 ms. The output of the eat node is not connected to anything, so a plate is finished when the body that eats it returns. By default there is nothing in front of the eat nodes; an optional think stage is described in [Changing the settings](#changing-the-settings).

| Implementation | How the chopsticks are held |
|---|---|
| Join-based (`philosophers_joins`) | Each chopstick is a pointer in a `buffer_node`. Each eat node is a `resource_composite_node` from `resource_common.h`: a `buffer_node` for plates, a reserving `join_node` that pairs a plate with both chopsticks, and a `multifunction_node` with the `queueing` policy. The body puts the chopsticks back in their `buffer_node`s when it is done. Unlike `workflow_runner`, there is no `rejecting` variant. |
| `resource_limiter` (`philosophers_limited`) | Each chopstick is a pointer held by its own `resource_limiter`, and each eat node is a `resource_limited_node`, which acquires both chopsticks before its body runs and releases them after the body returns. |

## The two variants

The variants run in this order, each with a new graph and new chopsticks:

| Variant | Implementation |
|---|---|
| `philosophers_joins` | Join-based |
| `philosophers_limited` | `resource_limiter` |

Each variant writes two files named after it: `<variant>.csv` and `<variant>.json`. Both variants deliver the plates in the same way.

### Delivering the plates

Each variant delivers 100 rounds of plates, one plate to each philosopher per round. The first two rounds are delivered back to back, and after that one round every 25 ms, 2.5 times the eat time. The thread that delivers the plates busy-waits between rounds.

25 ms is the fastest rate the table can sustain. A meal takes two of the five chopsticks, and any three philosophers include two neighbours, so at most two philosophers eat at once and a round of five meals takes at least 2.5 meal times. That rate is reachable: the pairs Archimedes and Confucius, Bakunin and Democritus, Confucius and Euclid, Democritus and Archimedes, and Euclid and Bakunin take turns for 10 ms each. Every philosopher is in two of the five pairs, so each one eats twice every 50 ms.

Keeping up therefore needs two philosophers eating the whole time. The extra round at the start gives every philosopher a plate waiting, so that two can always be eating. Time with fewer than two philosophers eating while plates wait is never made up before the input stops. The plates it delayed stay on the table, so the number of plates in flight rises and stays up.

When a philosopher finishes, each of their chopsticks is wanted by the neighbour on that side, and a neighbour can eat only once they hold both of theirs. How the implementation hands out the chopsticks decides whether two philosophers keep eating.

## Running the benchmark

Configure oneTBB with `-DTBB_TEST_PERF=ON` and build the `philosophers` target. The executable is placed in the build's output directory, next to the oneTBB library:

```sh
cmake -S . -B build/perf -DCMAKE_BUILD_TYPE=Release -DTBB_TEST_PERF=ON
cmake --build build/perf --target philosophers
```

`philosophers` takes no command-line options. Its only output on stdout is a `Lazy trace written to <file>` line as each trace file is written. It writes its four output files to the current directory, replacing those of an earlier run. Each variant takes at least 2.45 s: 98 periods of 25 ms between rounds, plus the time to eat the plates still on the table when the last round is delivered. A whole run therefore takes at least 4.9 s.

After each variant, `philosophers` checks that every philosopher ate all of their plates and that each chopstick was used for every meal of the two philosophers who share it. A failed check is reported as an `Error:` line on stderr, and the exit code is then 1 instead of 0.

The bodies run on oneTBB worker threads, because the thread that delivers the plates busy-waits between rounds. At most two eat bodies run at once, so the machine needs at least three hardware threads for the bodies to start on time.

Tracing is always compiled into `philosophers`. The `TBB_TEST_PERF_TRACE` CMake option does not apply to it. If `philosophers.cpp` is compiled by hand with `USE_TRACE=0`, it writes no files and instead prints `Elapsed time: <seconds> seconds` for each variant. The checks still run.

### Changing the settings

The settings are global variables in `philosophers.cpp`, shared by both variants:

| Variable | Value | Meaning |
|---|---|---|
| `g_num_meals` | `100` | Number of rounds, and so of plates per philosopher. |
| `g_eat_time_us` | `10000` | Body time of each eat node, in microseconds. |
| `g_think_time_us` | `0` | Body time of each think node, in microseconds. `0` means there are no think nodes. |

The rounds after the second are delivered `2.5 * g_eat_time_us` apart, so after a change to the eat time the plates still arrive at the fastest rate the table can sustain. The number of philosophers is fixed at five, and the factor of 2.5 holds only for five.

With `g_think_time_us` above 0, each philosopher gets a serial `function_node` in front of their eat node, so each plate is thought about before it is eaten. Thinking holds no chopsticks, and a philosopher can think about one plate while eating the one before. A think node takes one plate at a time, so keep `g_think_time_us` at or below `2.5 * g_eat_time_us`, or plates wait for the think node instead of for chopsticks. Up to five think bodies and two eat bodies can then run at once, so counting the thread that delivers the plates, the machine needs at least eight hardware threads.

## Output

### CSV files

Each CSV file records how many plates were on the table during the run, and how long the run took. For example, the start of a run of `philosophers_joins`:

```
join iteration, active messages, Archimedes, Bakunin, Confucius, Democritus, Euclid
0, 0, 0, 0, 0, 0, 0
1, 5, 1, 1, 1, 1, 1
2, 8, 1, 2, 2, 1, 2
...
```

- **The header line** starts with `join iteration, active messages` for the join-based variant and `limited iteration, active messages` for the `resource_limiter` variant, followed by the names of the five philosophers.
- **One line per round**, 100 in all, with the round number, the number of active plates, and then the active plates of each philosopher in the order of the header. The second column is the sum of the last five. The counts are read at the start of the round, after the wait and before its plates are delivered. A plate is active from just before it is delivered until the philosopher has eaten it, so the counts include plates waiting for chopsticks and, with a think time, plates being thought about, as well as those being eaten.
- **The last line** is `total time (us), <time>`: the time in microseconds from just before the first round is delivered until every plate has been eaten. It is written in the default stream format, which usually means scientific notation with 6 significant digits.

An implementation that keeps up holds the active count small and steady. A count that keeps rising means the philosophers are eating more slowly than plates arrive. Because the plates arrive at the fastest rate the table can sustain, that happens whenever fewer than two philosophers are eating while plates wait. Every plate then waits longer, and memory consumption would grow with the count if the plates were large messages. The columns for the philosophers show whether a backlog is spread around the table or builds up in front of particular philosophers.

The plates still on the table when the last round is delivered are eaten at most two at a time, so a backlog adds at least 5 ms, half the eat time, to the total time for each plate left.

### Trace files

Each trace file is a JSON file in the Trace Event Format, written by the trace collector (see [Using the trace collector](../../common/TRACE_COLLECTOR_README.md)). The collector keeps the events in memory and writes the file when its variant finishes. It can be opened in [Perfetto](https://ui.perfetto.dev). The trace has:

- **One process**, numbered 200 in the join-based trace and 100 in the `resource_limiter` trace. Its events have the category `philosophers` in both.
- **One track per philosopher**, numbered 1 to 5 and named after the philosopher. With a think time, tracks 6 to 10 are named `<philosopher> thinking`. `workflow_runner` instead has one track per worker thread.
- **One slice per meal**, named `<philosopher>_is_eating`, and with a think time one slice per plate thought about, named `<philosopher>_is_thinking`. Slice names don't include the plate number. A `resource_limited_node` releases its chopsticks only after its body returns. In the join-based variant, the slice ends just before the body puts its chopsticks back, so in both variants a slice ends before a neighbour that needs the same chopstick can start.

Timestamps are in microseconds from when the variant's trace collector was created, just before its chopsticks and graph were set up. The trace has no events for the deliveries, and doesn't record which thread ran each body.

### Viewing a trace in Perfetto

Open [ui.perfetto.dev](https://ui.perfetto.dev), choose **Open trace file** in the left sidebar, and select the trace. The trace is processed in your browser and is not uploaded. To compare the two variants, open each one in its own browser tab.

The tracks show the philosophers rather than the worker threads used in `workflow_runner`'s traces. This is safe because every eat node and think node is serial: slices on a track never overlap, and each track shows exactly when its philosopher was eating or thinking.

Neighbours share a chopstick, so the eating slices of two neighbours never overlap, and at most two of the five eating tracks have a slice at any time. Archimedes and Euclid are neighbours too, although their tracks are at opposite ends.

Things to look at:

- **How many philosophers are eating.** Two eating at almost every moment while plates wait means the chopsticks are fully used. A stretch with only one eating slice is time that is lost for the rest of the run, and it shows as a rise in the active count in the CSV file.
- **Whether every philosopher gets turns at the same rate.** A philosopher whose two chopsticks are seldom free at the same time eats less often, and their column in the CSV file grows.
- **Matching the CSV file.** The rounds after the first are delivered 25 ms apart, so the CSV line for round *n*, for *n* of 1 or more, is written about (*n* − 1) × 25 ms after the first round is delivered, which is shortly after the start of the trace.
