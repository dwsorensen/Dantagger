#pragma once

// Where a backend's run delivers its raw chunks: the measurement engine (in
// a client process, or Python / the app with an offline source) or the
// server's publisher (dantagger-server, which shares one board's chunks with
// every client through a shared-memory ring).

#include "common.hpp"
#include "warnings.hpp"

namespace dt {

class ChunkSink {
public:
    virtual ~ChunkSink() = default;
    // Queues a chunk.  The engine blocks while its queue is over budget; the
    // server's publisher never blocks (a slow client loses data instead).
    virtual void push(RawChunk&& chunk) = 0;
    // Warnings of the run (overflow, late tags, ...).
    virtual WarningLog& log() = 0;
    // Readout limit per channel (events/s) of the run's capture format, for
    // the saturation warning; 0 = off.
    virtual void set_saturation_limit(double events_per_s) = 0;
};

}  // namespace dt
