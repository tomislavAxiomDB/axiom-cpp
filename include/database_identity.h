#pragma once
#include "axiom/status.h"
#include <string>

namespace axiom {
// Stable, random database namespace. Checkpoints/restores retain it; immutable
// backup object names also include physical file identity and content checksum.
Status ReadDatabaseIdentity(const std::string& directory, std::string* identity);
Status EnsureDatabaseIdentity(const std::string& directory);
}
