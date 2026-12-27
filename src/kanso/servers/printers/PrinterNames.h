#ifndef KANSO_PRINTER_NAMES_H
#define KANSO_PRINTER_NAMES_H

// Names and texts of the printer service, apart from CUPS so that tests can
// run them on the build PC.

#include <set>
#include <string>
#include <vector>

// Letters, digits, _ and -, not empty, not in taken.
std::string QueueName(const std::string& printer,
	const std::set<std::string>& taken);

// One line without control characters, cut between whole characters.
std::string OneLine(const std::string& text, size_t most);

// What the printer says is wrong ("media-empty-error"), in plain words, the
// thing to fix first. Empty when nothing is wrong. trouble tells whether it
// keeps the printer from printing.
std::string PlainReason(const std::vector<std::string>& reasons,
	bool* trouble);

// CUPS reports a printer it cannot reach only as a message, not as a reason.
bool SaysUnreachable(const std::string& message);

#endif
