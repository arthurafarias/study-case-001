# The Battle on Parsing Expressions: Tokenizer vs Regex vs Split vs strtok, Measured

*Six ways to parse an access log in C++, benchmarked on the same 200,000 lines — and why the winner is 18x faster than the tokenizer.*

---

There are multiple ways of parsing expressions, and the literature on it is vast and well consolidated in computer science. It is great that we can stand on that work and build really performant things.

I normally presume that, in C++, using PEGs is a better idea than using regex — you can take a lot of that and build nice grammar parsers. I have myself developed a lot on top of parsing expression grammars, because I do a lot of serialization, including JSON serialization and others.

The maintainability of regular expressions is a little complicated. I personally don't like how they can be surprising in different cases, and it is difficult to keep track of what exactly is being done in big code bases. When the thing really scales, it is easy to switch over a mix of parsing state machines and the expressions themselves — and then it gets complicated to keep track of so many branching cases.

Anyway. Let's actually put on the proof.

## The experiment

The setup is a comparative study on Apache/NCSA-style access-log lines:

```
1.47.58.204 - nobody [10/Oct/2019:07:43:12 +0500] "GET /index.html HTTP/1.1" 404 123
```

200,000 randomly generated but always well-formed lines (~17.7 MiB), seven repetitions per variant, seed fixed at 42. Every variant must extract the unique set of IPs that produced a 4xx response, and — before any timing is reported — **every variant must agree on that set**. This run: 29,987 unique 4xx IPs from all six variants, zero parse failures. If the gate fails, the timings are void.

The six contenders:

1. **Tokenizer, fresh stream** — a hand-written grammar over iostreams: custom `token` and `delimiter` extractors composed into `operator>>(istream&, log_object&)`, with a new `istringstream` constructed per line (exactly as in the original `main.cpp`).
2. **Tokenizer, reused stream** — the same grammar, but one `istringstream` reused via `str()`.
3. **`regex_search` (full line)** — one anchored regex with nine capture groups filling a `log_object`.
4. **`regex_search` (targeted)** — a regex capturing only the IP and the status.
5. **`ranges::split`** — split the line on spaces, take field 0 and field 8.
6. **`strtok`** — the classic C tokenizer, fields 0 and 8.

## The results

Run on this machine (`g++`, C++23, `-O2`, minimum of seven repetitions):

```
lines: 200000  (~17.7 MiB)  seed: 42  reps: 7
unique 4xx IPs (all variants must agree): 29987

variant                                              min ms     med ms ns/line (min)      MiB/s
tokenizer (istringstream per line, as in main.cpp)      248.9      250.3         1244       71.0
tokenizer (reused istringstream)                      237.7      237.9         1188       74.4
regex_search (full line -> log_object)                530.0      535.0         2650       33.4
regex_search (ip + status only)                       442.1      446.0         2211       40.0
ranges::split (ip + status only)                       27.1       27.2          135      652.9
strtok (C, ip + status only)                           42.0       42.0          210      420.9
```

The spread is striking: **648 MiB/s versus 33 MiB/s**. Same input, same compiler, same machine. Here is why each variant lands where it lands.

## Why the tokenizer is slow-ish (and why reuse helps a little)

The tokenizer is a genuinely nice piece of design: a tiny grammar over iostreams, built from composable extractors — `token` (read until whitespace, `]` or `"`), `delimiter` (match a literal), `repeat` (one or more delimiters) — composed into a declarative reading of the whole line:

```cpp
is >> token{entry.ip} >> delimiter{"-"} >> repeat{space{}} >> token{entry.user}
   >> delimiter{"["} >> token{entry.date} >> token{entry.timezone} >> delimiter{"]"}
   >> ... >> token{entry.http_response_status_code} >> repeat{space{}} >> token{entry.unknown};
```

It is maintainable and correct. But `std::istream` is not a performance API:

- Every `operator>>` goes through the stream's sentry, which checks stream state and (in a general program) flushes tied streams.
- Every `peek()` and `get()` is a virtual-ish call chain through the stream buffer with locale machinery sitting underneath.
- Each token is accumulated with `store += char` — branch per character, and a `std::string` that must be cleared and regrown per field, per line.

So the tokenizer lands at ~1.2 µs per line — about 70 MiB/s. Reusing the stream instead of constructing a fresh `istringstream` per line (which allocates a stream buffer and copies the whole line into it) buys roughly 5%. The grammar is fine; the *substrate* is the cost.

## Why regex is slower still

`std::regex` is the classic cautionary tale. The full-line variant parses at ~2.65 µs per line, **half the tokenizer's speed**:

- libstdc++'s `std::regex` engine is a backtracking matcher, not the Thompson NFA construction you'd get from RE2 or from a hand-compiled DFA. Each `[^ ]+` re-scans character by character through interpreted dispatch code.
- The pattern is compiled at runtime into an internal state machine; matching walks it with overhead per step.
- Each of the nine capture groups is copied out of the match results into a `std::string` — so `regex_search (full line -> log_object)` allocates and copies every field of every line, even the six fields the task never uses.

The targeted variant (capture IP and status only, skip the middle of the line) drops the copies and gets to ~2.2 µs — 17% faster than the full variant, but the engine overhead dominates. Even doing one-third of the semantic work, it stays in the same league of slowness, because the cost lives in the regex machinery, not in the fields.

And this is the maintainability point I keep coming back to: the regex approach is both the slowest *and* the hardest to read. One line of punctuation soup, `[^\]]+` and `[^ ]+` everywhere, and when the log format grows an optional field, you are editing a character class at midnight. Regexes can surprise you in edge cases, and in a big code base it is genuinely difficult to keep track of what each one is actually doing.

## Why `ranges::split` is ~18x faster

```cpp
constexpr std::size_t split_ip_field = 0;
constexpr std::size_t split_status_field = 8;

for (const auto &part : std::views::split(std::string_view{line}, ' ')) {
  fields[count++] = std::string_view{&*part.begin(), ...};
}
entry.ip.assign(fields[split_ip_field]);
entry.http_response_status_code.assign(fields[split_status_field]);
```

**136 ns per line, 649 MiB/s.** Nothing clever is happening here, and that is the point. But "it does less work" is only the headline. The interesting part is *how little work the hardware is actually asked to do*, which I checked on the compiled binary: the hot loop of `parse_ranges_split` is three instructions per byte:

```asm
20660:  cmp    $0x20,%al        ; is this byte a space?
2066c:  je     <close_field>    ; delimiter found -> close the field
20675:  jne    20660            ; otherwise advance and loop
```

Load byte, compare, branch, advance. That is the entire scan. Here is why that shape wins:

- **Zero copies in the scan.** `views::split` yields pairs of iterators, and the fields are collected as `string_view`s pointing *into the line*. The split iterator itself is just two pointers. Nothing is allocated, nothing is copied — until the very end, when exactly two fields (IP and status) are `.assign`-ed into the result. Compare that to the regex variants, which copy nine `sub_match`s into `std::string`s per line, or the tokenizer, which builds nine strings character by character through the stream machinery.
- **Zero machinery per byte.** No stream sentry, no locale, no virtual stream-buffer call, no runtime-compiled pattern, no backtracking state. The disassembly above is the whole story: there is no call in the loop, because at `-O2` every layer of `views::split` — iterator traits, the subrange construction, the comparison — inlines away. What remains is the algorithm's irreducible core.
- **Lazy and bounded.** The scan stops copying after field 8 and only counts what follows; the per-line fixed cost is the `entry = log_object{}` reset (nine string move-assigns — cheap, since the strings are empty and in SSO) plus the two final assigns. The bytes in between are merely *seen*, never materialized.
- **Predictable branches, streamed memory.** A line has ~90 bytes and ~10 spaces, so the `je` in the loop is taken roughly once per nine iterations — the branch predictor is nearly always right. The lines live contiguously in a `vector<string>`, so the hardware prefetcher streams them; the data is in cache before the loop asks for it.

One honest refinement to the usual "it's memory-bound" story: 649 MiB/s is still an order of magnitude below what DRAM can deliver on a modern desktop. So the split variant is *not* yet limited by the memory system — it is limited by its own one-compare-per-byte scalar loop, which at ~1.5 ns per byte (about five CPU cycles per byte) is exactly the floor a branch-per-byte scanner hits. That is what "fast" means here: the algorithm has been reduced to the point where its cost is the cost of *looking at the data*, not the cost of any abstraction wrapped around it. A `memchr`-based or SIMD scanner would push the same idea further — several GiB/s per core — but that is optimizing the same loop, not escaping it.

This is the "parsing state machine" end of the spectrum: when the problem really scales, you trade the generality of an expressive grammar for a flat loop that does exactly the work required and nothing more.

## Where strtok lands: fast, but not free

The classic C answer to "just split the string" had to be in the race:

```cpp
static thread_local std::string buffer;
buffer.assign(line);                       // strtok mutates its input

char *token = std::strtok(buffer.data(), " ");
for (std::size_t index = 0; token != nullptr; ++index) {
  if (index == split_ip_field) entry.ip.assign(token);
  else if (index == split_status_field) { entry.http_response_status_code.assign(token); return true; }
  token = std::strtok(nullptr, " ");
}
```

**210 ns per line, 421 MiB/s** — six times faster than the tokenizer, but a clear 55% behind `ranges::split`. That gap is instructive, because strtok is *also* just a byte scanner under the hood. It pays for four things the range does not:

- **The defensive copy.** `strtok` writes NUL terminators into the buffer it scans, so it cannot run on a `const std::string&`. Every line is first copied into a reusable mutable buffer — an extra full pass over the data that `views::split` never pays, because it reads `string_view`s pointing into the original line.
- **Hidden global state.** `strtok` remembers its position in a static (internal) variable: every call reads and writes it, which is also exactly why the function is a thread-safety hazard and why POSIX added `strtok_r`. The benchmark is single-threaded so the state is never contended — but the save/restore is still there, and it is still a global you cannot see.
- **Call-based scanning.** strtok advances by calling delimiter-skipping helpers (strspn/strcspn-style) once per token — about ten calls per line, each with its own setup, instead of the split loop's three inlined instructions per byte.
- **Different semantics for free.** strtok collapses runs of delimiters and skips leading ones; `views::split` yields empty fields for consecutive delimiters. On this generator's single-space data they agree (the correctness gate proves it), but they are not the same function — one more case of a tool being surprising exactly where its contract is implicit.

The lesson I take from the pair: C's toolkit is genuinely fast — 210 ns/line without any C++ machinery at all — but "classic and simple" is not the same as "minimal work". The zero-copy range wins not because C++ is clever, but because it is the variant that touches the data exactly once and copies almost nothing. strtok touches every line twice (copy, then scan) and carries state between calls to do it.

## The trade, stated honestly

| Variant | ns/line | MiB/s | What you get |
|---|---:|---:|---|
| tokenizer (fresh stream) | 1244 | 71 | full grammar, all fields, composable |
| tokenizer (reused stream) | 1188 | 74 | same, minus per-line construction |
| regex (full line) | 2650 | 33 | all fields, one line of pattern |
| regex (targeted) | 2211 | 40 | two fields, same engine overhead |
| ranges::split | 135 | 653 | two fields, raw speed, zero copies |
| strtok | 210 | 421 | two fields, C speed, pays a copy + global state |

Each approach buys something and pays something:

- The **tokenizer** gives you a real, extensible grammar — the PEG-flavoured approach I trust for serialization work. You pay iostream overhead for it.
- **Regex** is the worst of both worlds here: slow and hard to maintain. `std::regex` earns its reputation.
- **`ranges::split`** is what you reach for when the format is rigid, the fields are positionally delimited, and you need throughput. It gives up the grammar's robustness (a quoted string containing a space would break it) and in exchange it runs at the speed of the memory system.
- **`strtok`** is the portable, dependency-free answer that gets you within striking distance of the range — but it mutates its input, hides its position in a global, and merges consecutive delimiters, so read its contract before you trust it.

The methodology mattered as much as the numbers: with a fixed seed, a correctness gate that all variants must agree on the answer before any timing is printed, and min/median over repetitions, the comparison is apples to apples. Fast code starts with *measuring* which part is actually slow — and in parsing, the framework you parse through (streams, regex engines) is usually the slow part, not the grammar itself.

The next step up from the split would be a compiled PEG or a hand-rolled DFA over the same single pass — same speed class as `ranges::split`, but with the grammar's expressiveness back. That is the direction I usually take when a parser needs both: correctness you can read, and speed you can measure.
