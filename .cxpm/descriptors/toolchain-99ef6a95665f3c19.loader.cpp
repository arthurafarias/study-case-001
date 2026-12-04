#include <cx/pm/toolchain_descriptor.hpp>
#include <cx/pm/schema_version.hpp>
extern "C" int cxpm_descriptor_schema() {
  return cx::pm::descriptor_schema_version;
}
extern cx::pm::toolchain_descriptor toolchain;
extern "C" const cx::pm::toolchain_descriptor *get_toolchain() {
  return &::toolchain;
}
