#ifndef YCSB_C_PHASE_DRIVER_H_
#define YCSB_C_PHASE_DRIVER_H_

#include "utils/properties.h"

namespace ycsbc {
// Opt-in common driver. Returns nonzero on any failed logical operation or
// engine call, invalid schedule, exhausted insertion horizon, or metric loss.
int RunPhaseEvaluation(utils::Properties props);
}
#endif
