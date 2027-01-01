# Random Access Memory: performance of modern processors on sparse memory loads

Memory is a hierarchy: small, fast caches on top of large, relatively slow RAM. How well does a processor hold up when an access pattern exposes the weakness in that relationship?

[Daniel Lemire](https://lemire.me/blog/2026/12/18/with-zen-6-amd-remains-the-memory-level-parallelism-champion/) put forth a test that answers this question. This project examines its edge cases to better understand the result, a path that led to a number of findings: how compilers handle these loops, how many memory requests a processor can sustain, what balance of instructions keeps them flowing, and where hand-picked instructions remove a bottleneck. Finer points require further investigation.

## Building the system

Requires CMake 3.21+, Ninja, and a C++20 compiler. Run from the project's top folder:

```bash
cmake --preset gcc
cmake --build build/gcc
./build/gcc/mlp_bench
```

Or on Linux, `bash run_all.sh` builds and runs GCC and Clang with large and small pages. Four runs, about five minutes.

| System | Presets |
|---|---|
| Linux | `gcc`, `clang` |
| macOS | `clang` (untested) |
| Windows | `mingw`, `msvc`, `clang-cl` |

`msvc` and `clang-cl` need a Visual Studio developer prompt. If you install a compiler after a failed try, delete `build/` first.

The test uses 1 GiB of memory. Results print to the console and are saved in `web/`, where each run gets its own page to open in a browser. Add `--4k` to turn large pages off.

<details>
<summary>Where everything goes</summary>

```
fanout/
├── main.cpp            the tests
├── mlp_report.h        writes the results
├── CMakeLists.txt      compiler flags
├── CMakePresets.json   one preset per compiler
├── run_all.sh          builds and runs everything on Linux
├── build/<preset>/     the program lands here
└── web/
    ├── index.html      opens the featured comparison
    ├── metrics.html    draws the graphs
    ├── <run>.js        one run's data
    └── <run>.html      opens that run in metrics.html
```

**Run from `fanout/`, not from the build folder.** Results go to `web/` under the working directory, and the graph pages need `metrics.html` beside them. In CLion, set the run configuration's working directory to `$ProjectFileDir$`.

To compare runs, list them in the address: `metrics.html?run=first,second`

</details>

<!-- CLION and VISUAL STUDIO notes go here -->

![Requests in flight against requests offered. The runs settle into four bands: Strix Halo near 55, 9950X3D near 38, 7735HS laptop near 21 and Raspberry Pi 5 near 10.](web/mlp_graph_light.png)

![Requests in flight against requests offered. The runs settle into four bands: Strix Halo near 55, 9950X3D near 38, 7735HS laptop near 21 and Raspberry Pi 5 near 10.](web/mlp_graph.png)




## The story continues

Concurrency is a familiar term, yet reading Lemire's post testing its bounds left me unsure what the results meant. One poster read them as a bandwidth test. I looked at the memory-level parallelism number and wondered how it was calculated. What follows traces how those numbers are produced and why our tools, from compiler to processor, may not always report them accurately.

**Key Contributions**

- **Block Fanout** (schmide)
- **Vector Register XOR** (Gemini)
- **Three Point Floor** (Claude)

Over a week, I bounced the concept of Lemire's test between Gemini and Claude. The successes and failures along the way produced a better understanding of the problem and a framework that distills those tests into consistent results. The first part covers the process itself. The compiler issues encountered along the way follow.

## The Process

### Building a Baseline

Gemini and I discussed the algorithms and steps necessary to make a working model. Large buffers, crafted paths, expanding loops with random entry points.

On the data side, we chose Sattolo's algorithm to fill a Hamiltonian cycle in a sufficiently large buffer so pseudorandom walks would force the CPU out of its cache. From there, we used templates with `std::index_sequence` to craft timed loops, allowing us to expand our concurrent memory access.

A few simple calls and wrapping the loops in timers gave us our first output. Honestly, I was mostly ignoring the results at this point. We got data, I saw the curve, and we went back to improving the system.

### Block Fanout

Man with one watch always knows what time it is, man with two is never sure.

Generating one curve shows one view, and even then the numbers varied between runs and compilers. We needed to diversify the tests. I came up with what is now called Block Fanout.

Lemire's algorithm runs dependent loads, each pulling a 64-bit address from a different point in the dataset. Each chain is a lane. Even though those operations can schedule out of order to some degree, a stalled lane can still hold up retirement, and holding a pointer for every lane drives up register pressure as the lane count grows.

Block Fanout takes advantage of neighboring pointers on the same cache line to magnify loads. By XORing what they point to into a sink, the compiler is unable to optimize out those loads. Fewer pointers, fewer lanes, more sparse memory loads.

### Trust Nothing Once

Having two tests, we moved on to different compilers, Windows, Linux, 4k pages, and tighter sampling.

Enabling large pages on Windows is no small task, and at this point we had very little idea why changing one flag or using a different compiler would have one test run fast while the other tanked. One saving grace was our short runtimes. Change a flag, try another compiler, everything could be done in 5 minutes. Fast iterations led to messy CMake presets, so as we cleaned up and unified the build system, we decided to do the Linux port.

My Linux box is a 128GB Strix Halo, so the port got us a second machine, a second OS and large pages all at once. We went from 3 tests (MSVC, GCC and Clang on Windows) to 7, adding GCC and Clang on Linux, each with 4k and 2M pages.

Single runs were not trustworthy either. Around this point Claude came in and moved the sweep to 11 passes per lane count, each from a fresh starting point, so one bad run could no longer bend the curve. Claude also added a check that the OS had actually handed over the large pages, instead of quietly falling back to 4k.

What did we find? More variance, and odd cases where one test would tank while the other ran fine. Switch compilers and they traded places. That story is gathered in the compiler section, but this was where we stopped assuming the binary matched the source.

### Finding the Knee

The numbers would sometimes come in all over the place, and I, the human of the bunch, could not quickly eyeball what concurrency they resolved to. I would paste the data of a run and ask what the numbers meant.

Even though our runs had not converged, the need to distill them to a single point became ever more apparent. I asked what methods the AIs were using to determine the concurrency, and got back hinge and knee. Tired from looking at object dumps, I instructed each AI to make a routine to automate the analysis of the curves.

What came back was the Hinge and the Three Point Floor.

#### Hinge (Gemini)

Hinge is a routine I put together to extract a concurrency number from a sweep without anyone having to squint at a chart.

Looking at the raw dumps, the math on paper is simple. While the core still has free load tracking slots, time per load drops as 1/k. Once those slots fill up, adding lanes stops hiding latency and the curve goes flat. Take the single lane latency, divide by that floor, and you have the concurrency.

The actual data rarely cooperated. Real hardware rounds off the corner instead of turning at 90 degrees, and the flat part past saturation tends to wobble or creep upward once loop overhead kicks in. Taking the single fastest reading as the floor meant one lucky sample could skew the whole run. Fitting one curve across the entire sweep meant a messy tail on the right would pull the answer off.

Noticing that the data really lives in two separate regimes led to treating it as a two piece fit. The routine tests candidate breakpoints across the sweep, fitting the 1/k drop on the left and a flat floor on the right, then scoring how badly the real measurements miss that model. The breakpoint with the lowest total error wins, and the spot where the drop meets the floor gives the knee.

#### Three Point Floor (Claude)

Three Point Floor is what was left after I threw out my first idea.

That first idea was to fit a smooth curve through every point, with three dials to tune. It read 56 on data that clearly settled at 54. Given only part of a run, it guessed anywhere from 41 to 71 and never sounded unsure.

*Why model the slope at all? The answer is at the bottom.* So I took the lowest point. *But the lowest point might just be lucky.* Then no point gets trusted alone. Each one is looked at with its two neighbors, and only the middle of the three is kept. A single odd sample, fast or slow, drops out by itself. The lowest of those middles is the floor, and one lane's time divided by the floor is the concurrency.

*And if the run stopped before the floor?* Then it should say so. Unless the sweep went at least one and a half times past the answer, it reports "at least" instead of "about."

To test it, I corrupted two of Lemire's 100 samples. The answer stayed at 53.9. Cut off at 28 lanes, it said "at least 26.7."

#### Two Readings

The models started to agree. Not the concurrency loops, which were still all over the place, but the two AIs reading them. Above are the accounts from each, Gemini and Claude respectively. There is a certain satisfaction in seeing two independent methods return nearly the same result. Even better when one lands slightly above and the other slightly below, acting like a bounding volume.

When I presented each model to the other AI, there was genuine interest in the other's work. I remember one saying something to the effect that the other was an efficient and elegant way of computing it.

### The Prefetch Cliff

Edge cases win races. The Tortoise and the Hare. Dodgeball: A True Underdog Story.

I had written off the 16 wide Fanout as a future Mac issue. Apple's cache lines are 128 bytes, ours are 64, and I was happy to let it tank.

Claude wasn't. On x86, 16 wide spans two cache lines, and half of the loads could not start until the second one arrived, at the cost of a full load from memory. The claim was that asking for that line early would put 16 wide right back with the others. One line of code, and on the Strix it went from 4.76 to 2.64 ns.

Things would level out in the next part, but Fanout 16 with prefetch became the most consistent loop we had. A leader that helped measure the rest of the field.

It is a bit of a cheat, since it fetches 17 lines for every 16 loads. Is the code better with it? Yeah.

### Bigger Bar Better

These go to 11, across the board.

We had it all, though a lot of the story is buried in The Compilers. The loops were mostly in agreement, and each calculated concurrency was mostly in its expected range. A less motley crew would ship it. We ran it again, looked at the numbers, and questioned why one run would return a 34 and the next a 37. Everyone ignored 16 wide without prefetch, but it still kept finishing.

Each set of 11 passes reports two numbers, a median and a minimum. We took the median, like good maths. But Lemire's loop runs every lane from 1 to 128, and I was watching how it converged at the end of a run. The median would jump around by 0.10 to 0.15 ns, sometimes even more, while the minimum achieved near 0.05 variation.

We could easily have left the Lemire model noisy and inconsistent. Using the minimum returned it to its rightful place in the field.

Bigger Bar Better is a phrase known to the computing community. You can go out and find its lineage on your own. Lower times make taller bars, and the minimum made the tallest, steadiest bars we had. So we switched. The noise in the median was left on the floor, and every model fell into place.

### Reporting Pipeline

What seemed almost finished at the 3 day mark was bleeding into a week. Do we pack up and go home? Well, I am at home, and my two partners have their heads in the cloud. Time for a death march.

AIs read a page of numbers like a bedtime story. I needed the picture book. This is a product for all three of us, and you. We needed graphs.

I had some models from a much larger project, but they work differently and lack things this project needed. This is a much simpler system, and it made a great testbed for features that will flow back to their origin.

This is more an homage to what an AI can do if it has a base to work from, a clear target, and a human willing to try and keep up. It was a blur, but I think we knocked it out in less than 5 hours. Gemini was lead and I was along for the ride. Claude was still in the loop, not only reviewing ideas but doing that churning thing where they test while you watch the numbers go up.

With the data already in vectors from Finding the Knee, Gemini didn't miss a beat. I requested a change, they provided it. My compile failed, they knew where. With it running and producing good graphs, Claude found path and data inconsistencies.

Lines, toggles, multiple datasets, all in. Smooth interpolation remained. Setting the flag in ECharts, probably the right method for most charts, did not work for ours. Gemini to the rescue again. After hearing the problem, they knew the function: PCHIP. They crafted a loop, showed me where to put it, and like magic the curves are what you see today. Build it, look at those shiny curves.

## The Compilers

There is a phrase I've heard throughout my programming career.

*The compiler is smarter than you.*

What it really means is that the compiler is more diligent.

In this case, years of tuning for data in the cache set the optimizer up for failure. Missing on purpose threw it for a loop.

Two different tests and two different ways of reading them landed close together: about 54 to 57 requests in flight on a Strix Halo, and 38 to 40 on a 9950X3D. The algorithms were the easy part. Convincing three compilers to leave them alone was not.

Until this point the Lemire loop was expanded by a `std::index_sequence`. We investigated the possibility of register spillage. Its genesis, Lemire's Mac runs stopping at 28 on ARM with 31 general registers. The perfect victim. Theories stick around until you disprove them.

Looking at the object assembly, there was a run where Clang inserted `vpgatherqq` in the Fanout loop. Under normal circumstances, working in cache, that may be the optimal choice, but in this case vectorizing tanked performance. Compiler flags were cycled and some were lost in the process. They would return later.

I always looked sideways at the `std::index_sequence` expansion. Once the gathers were gone, the Fanout loops were efficient and they produced consistent results. What was preventing the compilers from properly optimizing the Lemire loop? A simple cascading loop was introduced so the compilers could unroll at their leisure. Things got a little better and a bit more consistent, but there was still a noticeable divide between the two methods and how the compilers processed them.

Next came the function calls, the fences, and a pragma to limit loop unrolling. Time to sample the field. MSVC produced good numbers, and there were points when the other two faltered and it remained consistent. It was a good check, but having no presence on the remaining platforms, it was lost to the process. The Clang numbers were there, but to our surprise GCC had regressed. We were playing a game of whack-a-mole where one fix would break another.

The compiler flags we cycled earlier were the cause of this imbalance. To stop Clang's gathers, we had turned the vectorizer off in both compilers. GCC had never used gathers. It was using vector registers to compute the XORs. A quick restore and GCC went from 3.08 back to 2.63 ns.

Intrinsics inserted in the right part of the loop, and GCC and Clang were producing the same results within the margin of error. The final compiler woe was behind us.

The final cleanup ensues. We have our numbers. The codebase has been put through the wringer. Further, we needed graphs to finalize the presentation. It is never smart to do two things at once, but more often than not that is what we end up doing. Graphs inserted, defines and includes cleaned up, and one little line is lost. We run the system and the numbers are off again. 56 to 48? Are we cursed? Nope, just missing `#define MLP_SSE2 1`.

## What It Told Us

### Lemire's Code Checks Out

As our system matured and we became confident in our process and numbers, it was finally time to investigate the program that inspired ours. I intentionally kept us in the dark, choosing to design rather than copy. This methodology proved its worth when the knee and three point floor converged (synchronicity). Part of this endeavor was premised on systems being register bound. Fanout revealing this was most likely not the case did not detract from its contributions.

28? When the original test ran through the public forums, the obvious conjectures were made. One side is faster, bandwidth determines the outcome, concurrency does, cache lines, and so forth. The Apple runs stopped at 28. I'm not a Mac guy, but I respect their hardware and never discount them in design.

Lemire's code ran on Linux. I daily Windows, and my Strix Halo is my primary Linux machine. It took little time to fork and compile, and the numbers were there. 28? A completely different x86 box and a Mac M4, the same number. Why?

We looked at the numbers as they returned, and a strange thing happened when GCC passed 28. 29 was the same result. This hiccup may have stopped the estimator early, as visually the numbers continued at their normal pace after that. We applied our knee and floor, and our numbers matched Lemire's routine. From the same run, the original cutoff read 28, the knee 52, and the floor 54.

A quick check with Clang did not show the 28 hiccup, though it topped out around 38. We looked at the code driving the loops and the assembly it was producing. Sadly, we cut this short, as this is a whole other realm and priorities have to prioritize.

### Limits in the Machines

Current status: four machines tested. Two Zen 5, one Zen 3+, and a Raspberry Pi 5. I have a few more systems that I'll get to in the new year.

| | Core | Pages | One lane | Time per load | In flight |
|---|---|---|---|---|---|
| Strix Halo | Zen 5 | 2M | 148 ns | 2.61 ns | **57** |
| | | 4k | 162 ns | 2.85 ns | **57** |
| 9950X3D | Zen 5 | 4k | 92 ns | 2.32 ns | **39** |
| 7735HS (laptop) | Zen 3+ | 2M | 100 ns | 5.06 ns | **20** |
| | | 4k | 117 ns | 5.65 ns | **21** |
| Pi 5 | Cortex-A76 | 32M | 111 ns | 11.86 ns | **9** |
| | | 16k | 124 ns | 11.92 ns | **10** |

*GCC, Fanout 8*

We've learned a lot, not only from Lemire's initial tests but from the journey we've started.

Open questions abound.

1. **Slower memory, same count.** 4k pages add 10% to a trip on the Strix and 18% on the laptop. The count barely moves on either one, which points to the core.
2. **Slower memory, same pace.** Smaller pages add 12% to a trip on the Pi, and it finishes loads just as fast by holding one more in flight. The core had room to spare, which points past it.
3. **Same core, different count.** The Strix and the 9950X3D are both Zen 5, and one stops at 57, the other at 39. So on the 9950X3D, something past the core is likely in the way.
4. **More isn't always faster.** The 9950X3D has nearly a third fewer in flight and still finishes first.

They may be answers? Future tests can solidify them.

I apologize to the Mac world for not working in that ecosystem. That can be your opportunity to round out this endeavor.

Always be testing.
 