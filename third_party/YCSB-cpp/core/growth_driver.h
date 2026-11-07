#pragma once
#include "utils/properties.h"

namespace ycsbc {
// Append a fixed number of records to an existing keyspace. This separate
// scale-test mode never publishes an intermediate readable-key frontier.
int RunGrowthEvaluation(utils::Properties props);
}
