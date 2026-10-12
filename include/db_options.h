#pragma once
#include "database.h"

namespace axiom {
// Cold configuration mapping shared by Open and side-effect-free workload
// preflight. Internal engine defaults and all existing option defaults stay intact.
Status BuildPublicDatabaseConfig(const Options& options, const std::string& directory,
                                 DatabaseConfig* output);
}
