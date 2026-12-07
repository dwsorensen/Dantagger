#include "panels.hpp"

namespace app {

std::unique_ptr<Panel> make_panel(Kind kind, int id, int number) {
    switch (kind) {
    case Kind::countrate: return make_countrate_panel(id, number);
    case Kind::counter: return make_counter_panel(id, number);
    case Kind::histogram: return make_histogram_panel(id, number);
    case Kind::correlation: return make_correlation_panel(id, number);
    case Kind::histogram2d: return make_histogram2d_panel(id, number);
    case Kind::stream: return make_stream_panel(id, number);
    case Kind::pulsewidth: return make_pulsewidth_panel(id, number);
    }
    return nullptr;
}

}  // namespace app
