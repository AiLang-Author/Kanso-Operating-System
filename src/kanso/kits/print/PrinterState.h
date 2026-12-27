#ifndef KANSO_PRINTER_STATE_H
#define KANSO_PRINTER_STATE_H

// Reads what the printer service (kanso-printers) publishes: the printers it
// has made ready and the jobs they work on. Plain C++.

#include <map>
#include <string>
#include <vector>

struct ReadyPrinter {
	std::string	queue;		// the name lp takes
	std::string	name;		// what the printer calls itself
	std::string	model;
	std::string	place;
	std::string	media;		// its own paper, "iso_a4_210x297mm"
	std::string	state;		// idle, printing or stopped
	std::string	reason;		// in plain words, empty when all is well
	bool		trouble = false;	// the reason keeps it from printing
	bool		color = false;
	bool		duplex = false;
	bool		seen = false;	// it answered when last looked for
};

struct PrinterState {
	bool						ready = false;	// the service is working
	std::vector<ReadyPrinter>	printers;
	std::vector<std::string>	noDriver;		// connected, but nothing drives them
	std::map<int, std::string>	jobs;			// number to state

	const ReadyPrinter*			Find(const std::string& queue) const;

	static	PrinterState		Read();
	static	PrinterState		Parse(const std::string& text);
	// "look" searches for printers now, "jobs" reads the jobs again now.
	static	bool				Ask(const char* what);
};

#endif
