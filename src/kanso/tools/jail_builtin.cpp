#include "jail_builtin.h"

namespace kanso::jail {

bool
CatalogWithVSCode(const std::string& catalog, std::string* out)
{
	if (catalog.empty() || catalog[0] != '#' || catalog.back() != '\n')
		return false;
	if (catalog.find("\nvscode\t") != std::string::npos)
		return false;
	*out = catalog + "vscode\t" + kVSCodeWindow + "\t" + kVSCodeRoot + "\n";
	return true;
}

}  // namespace kanso::jail
