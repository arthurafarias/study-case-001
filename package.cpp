#include <cx/pm/project.hpp>
#include <cx/pm/target.hpp>

using namespace cx::pm;

// Comparative benchmark: direct tokenization vs regex vs ranges::split on
// randomly generated access-log lines. Run through `cxpm test` from the
// project root.
auto bench = cx::pm::target()
                 .name_set("studycase-001")
                 .version_set("0.1.0")
                 .type_set("executable")
                 .sources_append({"src/*.cpp"})
                 .options_append({compiler_options::standard_cxx23,
                                  compiler_options::optimize_speed,
                                  // The dev environment can export an
                                  // LD_LIBRARY_PATH with an older bundled
                                  // libstdc++; static linking keeps built
                                  // binaries runnable regardless of it.
                                  "-static-libstdc++", "-static-libgcc"})
                 .create();

auto project = cx::pm::project().target_set(bench).create();
