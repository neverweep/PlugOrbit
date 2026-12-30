#include "RunResultAggregator.h"

namespace hl {

RunResultAggregator& RunResultAggregator::instance() {
    static RunResultAggregator inst;
    return inst;
}

} // namespace hl
