// A jail this system brings itself. Init writes the sandbox catalog from
// the database, and the rows come from Init's own schema, so an update that
// leaves Init alone cannot add one. kanso-jaild adds this row when the
// catalog does not have it. Going back to an older kanso-jaild takes it
// away again.
#ifndef KANSO_JAIL_BUILTIN_H
#define KANSO_JAIL_BUILTIN_H

#include <string>

namespace kanso::jail {

constexpr const char* kVSCodeWindow = "/usr/lib/kanso/vscode/kanso-vscode-window";
constexpr const char* kVSCodeRoot = "/data/sandboxes/vscode";

// The catalog with VS Code's row. False, and out untouched, when the
// catalog already has a row of that name or has no header line (Init did
// not finish writing it).
bool CatalogWithVSCode(const std::string& catalog, std::string* out);

}  // namespace kanso::jail

#endif  // KANSO_JAIL_BUILTIN_H
