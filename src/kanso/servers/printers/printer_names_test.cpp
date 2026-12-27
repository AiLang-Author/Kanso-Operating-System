// Runs on the build PC and in the guest. Exits 1 on the first wrong answer.
#include "PrinterNames.h"

#include <PrinterState.h>

#include <stdio.h>

#define CHECK(condition) \
	if (!(condition)) { \
		fprintf(stderr, "line %d: %s\n", __LINE__, #condition); \
		return 1; \
	}

int
main()
{
	CHECK(QueueName("Brother HL-L2350DW series [abc]", {})
		== "Brother_HL-L2350DW_series_abc");
	CHECK(QueueName("--evil", {}) == "evil");
	CHECK(QueueName("", {}) == "Printer");
	CHECK(QueueName("\xe5\x8d\xb0", {}) == "Printer");
	CHECK(QueueName("Office", {"Office", "Office-2"}) == "Office-3");
	CHECK(QueueName(std::string(200, 'a'), {}).size() == 40);

	CHECK(OneLine("a\nstate=x\r\t", 50) == "a state=x");
	CHECK(OneLine("  hi  ", 50) == "hi");
	CHECK(OneLine("\xc3\xa9\xc3\xa9", 3) == "\xc3\xa9");
	CHECK(OneLine("", 5) == "" && OneLine("   ", 5) == "");

	bool trouble = true;
	CHECK(PlainReason({"none"}, &trouble) == "" && !trouble);
	CHECK(PlainReason({}, &trouble) == "");
	CHECK(PlainReason({"toner-low-report", "media-empty-error"}, &trouble)
		== "The printer is out of paper." && trouble);
	CHECK(PlainReason({"toner-low-report"}, &trouble)
		== "The toner is running low." && !trouble);
	CHECK(PlainReason({"offline-report"}, &trouble)
		== "The printer is not answering. Is it switched on?");

	CHECK(SaysUnreachable(
		"The printer may not exist or is unavailable at this time."));
	CHECK(SaysUnreachable("The printer is not responding."));
	CHECK(!SaysUnreachable("The printer is in use."));
	CHECK(!SaysUnreachable("Rendering completed") && !SaysUnreachable(""));

	PrinterState state = PrinterState::Parse("ready=1\nprinter=A\nname=A b\n"
		"trouble=1\nreason=x=y\nseen=1\nprinter=B\nname=C\njob=7\nqueue=A\n"
		"jobstate=printing\njob=8\njobstate=done");
	CHECK(state.ready && state.printers.size() == 2 && state.jobs.size() == 2);
	CHECK(state.Find("A") != NULL && state.Find("A")->reason == "x=y"
		&& state.Find("A")->trouble && state.Find("A")->seen);
	CHECK(!state.Find("B")->seen && state.Find("Z") == NULL);
	CHECK(state.jobs[7] == "printing" && state.jobs[8] == "done");
	CHECK(!PrinterState::Parse("").ready);
	CHECK(PrinterState::Parse("=\nname=x\njobstate=y\n\n").printers.empty());
	puts("printer names OK");
	return 0;
}
