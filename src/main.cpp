// Comparative study: direct tokenization vs regex matching on access-log lines.
//
// Variants benchmarked over the same randomly generated lines:
//   1. tokenizer  - the istream machinery from src/main.cpp, istringstream
//                   constructed per line (exactly as find_4xx_ips does)
//   2. tokenizer-reuse - same machinery, one istringstream reused via str()
//   3. regex-full - std::regex_match of the whole line into a log_object
//   4. regex-targeted - std::regex_search capturing only ip and status
//   5. ranges-split - views::split on spaces, fields 0 and 8
//   6. strtok - the classic C tokenizer (strtok), fields 0 and 8
//
// Correctness gate: every variant must yield the identical set of unique 4xx
// IPs before its timings are reported.

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <format>
#include <iostream>
#include <istream>
#include <iterator>
#include <numeric>
#include <random>
#include <ranges>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// ---------------------------------------------------------------------------
// Tokenizer machinery, copied verbatim from src/main.cpp
// ---------------------------------------------------------------------------

struct log_object {
  std::string ip;
  std::string user;
  std::string date;
  std::string timezone;
  std::string http_request_method;
  std::string http_request_resource;
  std::string http_request_version;
  std::string http_response_status_code;
  std::string unknown;
};

struct parse_error : std::runtime_error {
  using std::runtime_error::runtime_error;
};

struct token {
  token(std::string &store) : store(store) {}

  std::string &store;
};

bool token_stops_at(const int next) {
  if (next == std::char_traits<char>::eof() ||
      std::isspace(static_cast<unsigned char>(next))) {
    return true;
  }

  return next == ']' || next == '"';
}

std::istream &operator>>(std::istream &is, const token &token) {
  while (is.peek() != std::char_traits<char>::eof() &&
         std::isspace(static_cast<unsigned char>(is.peek()))) {
    is.get();
  }

  token.store.clear();

  while (!token_stops_at(is.peek())) {
    token.store += static_cast<char>(is.get());
  }

  if (token.store.empty()) {
    is.setstate(std::ios_base::failbit);
    throw parse_error("expected a token but the input ended");
  }

  return is;
}

struct delimiter {
  delimiter(const std::string &token) : token(token) {}

  std::string token;
};

bool match_literal(std::istream &is, const std::string &literal) {
  for (const char c : literal) {
    const int next = is.peek();

    if (next == std::char_traits<char>::eof() || next != c) {
      return false;
    }

    is.get();
  }

  return true;
}

std::istream &operator>>(std::istream &is, const delimiter &token) {
  is >> std::ws;

  if (!match_literal(is, token.token)) {
    is.setstate(std::ios_base::failbit);
    throw parse_error(std::format("expected delimiter \"{}\"", token.token));
  }

  return is;
}

struct space : delimiter {
  explicit space() : delimiter(" ") {}
};

struct repeat {
  repeat(const delimiter &value) : value(value) {}
  delimiter value;
};

std::istream &operator>>(std::istream &is, const repeat &token) {
  std::size_t matched = 0;

  while (match_literal(is, token.value.token)) {
    ++matched;
  }

  if (matched == 0) {
    is.setstate(std::ios_base::failbit);
    throw parse_error(
        std::format("expected at least one \"{}\"", token.value.token));
  }

  return is;
}

std::istream &operator>>(std::istream &is, log_object &entry) {
  is >> token{entry.ip} >> delimiter{"-"} >> repeat{space{}} >>
      token{entry.user} >> delimiter{"["} >> token{entry.date} >>
      token{entry.timezone} >> delimiter{"]"} >> repeat{space{}} >>
      delimiter{"\""} >> token{entry.http_request_method} >> repeat{space{}} >>
      token{entry.http_request_resource} >> repeat{space{}} >>
      token{entry.http_request_version} >> delimiter{"\""} >> repeat{space{}} >>
      token{entry.http_response_status_code} >> repeat{space{}} >>
      token{entry.unknown};
  return is;
}

// ---------------------------------------------------------------------------
// Random line generation (always well-formed, per the study's premise)
// ---------------------------------------------------------------------------

std::vector<std::string> generate_lines(std::size_t count, std::uint64_t seed) {
  static const char *methods[] = {"GET", "POST", "PUT", "DELETE", "HEAD"};
  static const char *resources[] = {
      "/index.html",      "/test.html",    "/smurf",
      "/foo/bar.html",    "/login",        "/healthcheck",
      "/admin",           "/blurf",        "/a/deep/nested/path/resource.html",
      "/api/v1/users/42", "/assets/app.js"};
  static const char *versions[] = {"HTTP/1.0", "HTTP/1.1", "HTTP/2"};
  static const char *statuses[] = {"200", "204", "301", "302", "400",
                                   "401", "403", "404", "418", "429",
                                   "500", "502"};
  static const char *junk[] = {"t7678", "123", "queued=backend-7"};

  std::mt19937_64 rng{seed};

  auto pick_status = [&]() -> std::string_view {
    const auto roll = rng() % 100;

    if (roll < 55) {
      return {"200"};
    }
    if (roll < 65) {
      return {"301"};
    }
    if (roll < 80) {
      return statuses[4 + rng() % 6]; // 400..429
    }
    if (roll < 92) {
      return statuses[10 + rng() % 2]; // 500..502
    }
    return {"-"};
  };

  std::vector<std::string> lines;
  lines.reserve(count);

  std::string line;
  line.reserve(160);

  for (std::size_t i = 0; i < count; ++i) {
    line.clear();
    std::format_to(std::back_inserter(line),
                   "{}.{}.{}.{} - nobody [10/Oct/2019:{:02d}:{:02d}:{:02d} "
                   "+0500] \"{} {} {}\" {} {}",
                   1 + rng() % 250, rng() % 256, rng() % 256, rng() % 256,
                   rng() % 24, rng() % 60, rng() % 60, methods[rng() % 5],
                   resources[rng() % 11], versions[rng() % 3], pick_status(),
                   rng() % 100000);

    if (rng() % 4 == 0) {
      line += ' ';
      line += junk[rng() % 3];
    }

    lines.push_back(line);
  }

  return lines;
}

// ---------------------------------------------------------------------------
// Parsing variants: each returns false when the line does not parse
// ---------------------------------------------------------------------------

bool is_4xx(std::string_view status) {
  return status.size() == 3 && status[0] == '4';
}

bool parse_tokenizer_fresh(const std::string &line, log_object &entry,
                           std::istringstream &) {
  entry = log_object{};

  std::istringstream fresh{line};
  fresh >> entry;

  return true;
}

bool parse_tokenizer_reuse(const std::string &line, log_object &entry,
                           std::istringstream &reused) {
  entry = log_object{};
  reused.clear();
  reused.str(line);
  reused >> entry;
  return true;
}

// Anchored search rather than regex_match: the tokenizer reads its nine
// fields and silently ignores anything trailing, so the regex must too.
const std::regex full_re(
    R"re(^([^ ]+) - ([^ ]+) \[([^ ]+) ([^\]]+)\] "([^ ]+) ([^ ]+) ([^ ]+)" ([^ ]+) ([^ ]+))re");

bool parse_regex_full(const std::string &line, log_object &entry,
                      std::istringstream &) {
  entry = log_object{};

  std::smatch match;

  if (!std::regex_search(line, match, full_re)) {
    return false;
  }

  entry.ip = match[1];
  entry.user = match[2];
  entry.date = match[3];
  entry.timezone = match[4];
  entry.http_request_method = match[5];
  entry.http_request_resource = match[6];
  entry.http_request_version = match[7];
  entry.http_response_status_code = match[8];
  entry.unknown = match[9];

  return true;
}

const std::regex
    targeted_re(R"re(^([^ ]+) - [^ ]+ \[[^\]]+\] "[^"]*" ([^ ]+))re");

bool parse_regex_targeted(const std::string &line, log_object &entry,
                          std::istringstream &) {
  entry = log_object{};

  std::smatch match;

  if (!std::regex_search(line, match, targeted_re)) {
    return false;
  }

  entry.ip = match[1];
  entry.http_response_status_code = match[2];

  return true;
}

// Field 0 is the ip, field 8 is the status: ip - user [date tz] "M r v" status
// size
constexpr std::size_t split_ip_field = 0;
constexpr std::size_t split_status_field = 8;

bool parse_ranges_split(const std::string &line, log_object &entry,
                        std::istringstream &) {

  entry = log_object{};
  auto count = 0;

  for (const auto &part :
       std::views::split(std::string_view{line}, ' ')) {

    if (count == split_ip_field) {
      entry.ip.assign(part.begin(), part.end());
    }

    if (count == split_status_field) {
      entry.http_response_status_code.assign(part.begin(), part.end());
    }

    count++;
  }

  if (count < split_status_field) {
    return false;
  }

  return true;
}

// strtok mutates the buffer it scans, so each line is copied into a reused
// buffer first. Plain strtok holds its position in hidden global state (the
// reentrant POSIX spelling, strtok_r, needs feature-test macros to be visible
// here); the benchmark is single-threaded, so that state is never contended.
// Fields 0 (ip) and 8 (status) are what the task needs.
bool parse_strtok(const std::string &line, log_object &entry,
                  std::istringstream &) {
  entry = log_object{};

  static thread_local std::string buffer;
  buffer.assign(line);

  char *token = std::strtok(buffer.data(), " ");

  for (std::size_t index = 0; token != nullptr; ++index) {
    if (index == split_ip_field) {
      entry.ip.assign(token);
    } else if (index == split_status_field) {
      entry.http_response_status_code.assign(token);
      return true;
    }

    token = std::strtok(nullptr, " ");
  }

  return false;
}

// ---------------------------------------------------------------------------
// Benchmark harness
// ---------------------------------------------------------------------------

using clock_type = std::chrono::steady_clock;

struct variant_result {
  std::string name;
  std::size_t unique_4xx = 0;
  std::size_t parse_failures = 0;
  std::vector<double> rep_ms;
};

template <typename Parse>
variant_result run_variant(const std::string &name,
                           const std::vector<std::string> &lines, int reps,
                           Parse parse) {
  variant_result result;
  result.name = name;

  for (int rep = 0; rep < reps; ++rep) {
    std::set<std::string> seen;
    std::size_t failures = 0;
    log_object entry;
    std::istringstream stream;

    const auto start = clock_type::now();

    for (const auto &line : lines) {
      const bool parsed = parse(line, entry, stream);

      if (!parsed) {
        ++failures;
        continue;
      }

      if (is_4xx(entry.http_response_status_code)) {
        seen.insert(entry.ip);
      }
    }

    const auto ms =
        std::chrono::duration<double, std::milli>(clock_type::now() - start)
            .count();

    result.rep_ms.push_back(ms);
    result.unique_4xx = seen.size();
    result.parse_failures = failures;
  }

  return result;
}

// Debug aid: print every field of a parsed object; [] marks an empty field.
void print_log_object(const std::string &variant, const log_object &entry) {
  std::cout << std::format(
      "  {}\n"
      "    ip=[{}] user=[{}] date=[{}] timezone=[{}]\n"
      "    method=[{}] resource=[{}] version=[{}]\n"
      "    status=[{}] unknown=[{}]\n",
      variant, entry.ip, entry.user, entry.date, entry.timezone,
      entry.http_request_method, entry.http_request_resource,
      entry.http_request_version, entry.http_response_status_code,
      entry.unknown);
}

int main(int argc, char *argv[]) {
  const std::size_t line_count = argc > 1 ? std::stoul(argv[1]) : 200000;
  const int reps = argc > 2 ? std::stoi(argv[2]) : 7;
  const std::uint64_t seed = argc > 3 ? std::stoull(argv[3]) : 42;

  auto lines = generate_lines(line_count, seed);

  // Dump mode: parse the first few lines with every variant and print the
  // resulting objects, to inspect which fields each variant fills.
  if (argc > 4 && std::string_view{argv[4]} == "dump") {
    constexpr std::size_t dump_lines = 3;
    std::cout << std::format(
        "first {} parsed log_objects per variant ([] = empty field):\n\n",
        dump_lines);
    log_object entry;
    std::istringstream stream;

    for (std::size_t i = 0; i < dump_lines && i < lines.size(); ++i) {
      std::cout << std::format("line: {}\n", lines[i]);

      parse_tokenizer_fresh(lines[i], entry, stream);
      print_log_object("tokenizer (fresh)", entry);
      parse_tokenizer_reuse(lines[i], entry, stream);
      print_log_object("tokenizer (reuse)", entry);
      parse_regex_full(lines[i], entry, stream);
      print_log_object("regex (full)", entry);
      parse_regex_targeted(lines[i], entry, stream);
      print_log_object("regex (targeted)", entry);
      parse_ranges_split(lines[i], entry, stream);
      print_log_object("ranges::split", entry);
      parse_strtok(lines[i], entry, stream);
      print_log_object("strtok", entry);
      std::cout << "\n";
    }

    return EXIT_SUCCESS;
  }

  const std::size_t total_bytes = std::accumulate(
      lines.begin(), lines.end(), std::size_t{0},
      [](std::size_t sum, const std::string &l) { return sum + l.size() + 1; });

  std::vector<variant_result> results;
  results.push_back(
      run_variant("tokenizer (istringstream per line, as in main.cpp)", lines,
                  reps, parse_tokenizer_fresh));
  results.push_back(run_variant("tokenizer (reused istringstream)", lines, reps,
                                parse_tokenizer_reuse));
  results.push_back(run_variant("regex_search (full line -> log_object)", lines,
                                reps, parse_regex_full));
  results.push_back(run_variant("regex_search (ip + status only)", lines, reps,
                                parse_regex_targeted));
  results.push_back(run_variant("ranges::split (ip + status only)", lines, reps,
                                parse_ranges_split));
  results.push_back(
      run_variant("strtok (C, ip + status only)", lines, reps, parse_strtok));

  // Correctness gate: the tokenizer (as written) is the reference; every other
  // variant must agree on the unique-4xx set size and on zero parse failures.
  const auto reference = results.front().unique_4xx;
  bool consistent = true;

  for (const auto &r : results) {
    consistent &= r.unique_4xx == reference && r.parse_failures == 0;
  }

  std::cout << std::format(
      "lines: {}  (~{:.1f} MiB)  seed: {}  reps: {}\n", line_count,
      static_cast<double>(total_bytes) / (1024.0 * 1024.0), seed, reps);
  std::cout << std::format("unique 4xx IPs (all variants must agree): {}\n\n",
                           reference);

  if (!consistent) {
    std::cerr << "CORRECTNESS GATE FAILED - timings are void\n";

    for (const auto &r : results) {
      std::cerr << std::format("  {}: unique={} failures={}\n", r.name,
                               r.unique_4xx, r.parse_failures);
    }

    return EXIT_FAILURE;
  }

  std::cout << std::format("{:<48} {:>10} {:>10} {:>12} {:>10}\n", "variant",
                           "min ms", "med ms", "ns/line (min)", "MiB/s");

  for (const auto &r : results) {
    auto sorted = r.rep_ms;
    std::ranges::sort(sorted);

    const double min_ms = sorted.front();
    const double med_ms = sorted[sorted.size() / 2];
    const double ns_per_line = min_ms * 1e6 / static_cast<double>(line_count);
    const double mib_per_s =
        static_cast<double>(total_bytes) / (1024.0 * 1024.0) / (min_ms / 1e3);

    std::cout << std::format("{:<48} {:>10.1f} {:>10.1f} {:>12.0f} {:>10.1f}\n",
                             r.name, min_ms, med_ms, ns_per_line, mib_per_s);
  }

  return EXIT_SUCCESS;
}
