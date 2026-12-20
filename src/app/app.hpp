// app.hpp - front-end entry point: CLI, configuration, frame loop, reporting.
//
// Exit codes:
//   0  success (including --help / --version / --print-config)
//   2  usage, configuration or input/output setup error (missing disc/BIOS/
//      string table, malformed config, bad CLI arguments)
//   1  runtime error (platform initialisation, frame-loop or save failures)
#pragma once

namespace wach::app {

int run(int argc, char** argv);

}  // namespace wach::app
