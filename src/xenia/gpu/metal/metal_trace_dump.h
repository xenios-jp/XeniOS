/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_TRACE_DUMP_H_
#define XENIA_GPU_METAL_METAL_TRACE_DUMP_H_

#include <functional>
#include <string>
#include <vector>

namespace xe {
namespace gpu {
class TracePlayer;
namespace metal {

class MetalCommandProcessor;

// Replays the trace in cvars::target_trace_file (or args[1]) and dumps its
// frames.
int trace_dump_main(const std::vector<std::string>& args);

// Loads the trace the same way and hands the replay to replay (the Trace
// Bench viewer) in place of the dump.
int trace_view_main(
    const std::vector<std::string>& args,
    std::function<int(MetalCommandProcessor*, TracePlayer*)> replay);

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_TRACE_DUMP_H_
