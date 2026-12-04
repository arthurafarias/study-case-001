#include <cx/pm/project_descriptor.hpp>
#include <cx/pm/schema_version.hpp>
extern "C" int cxpm_descriptor_schema() {
  return cx::pm::descriptor_schema_version;
}
extern cx::pm::project_descriptor project;
extern "C" const cx::pm::project_descriptor *get_project() {
  return &::project;
}
