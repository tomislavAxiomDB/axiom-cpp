#pragma once
#include "axiom/options.h"
#include "axiom/status.h"
namespace axiom {
Status CurrentOptionsFile(const std::string& directory, std::string* filename);
Status ValidatePersistedOptions(const std::string& directory, const Options& options);
Status PersistOptions(const std::string& directory, const Options& options);
}
