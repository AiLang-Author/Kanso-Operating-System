// The logged-in user, as written by PID 1. Native apps read this file.
// They do not read KANSO_SESSION_USER. KANSO_SESSION_FILE overrides the
// path for tests.
#ifndef KANSO_CORE_SESSION_USER_H
#define KANSO_CORE_SESSION_USER_H

#include <string>

namespace kanso {

// Empty when the file is missing or the text is not one ident
// ([A-Za-z_][A-Za-z0-9_]*, 1..48). A trailing newline is ignored.
// The file is read once per process.
std::string SessionUserName();

// Tests only: reads the file again. No other thread may be asking.
void TestingReloadSessionUser();

}  // namespace kanso

#endif  // KANSO_CORE_SESSION_USER_H
