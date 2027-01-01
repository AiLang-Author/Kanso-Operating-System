#include <stdio.h>

#include <NetworkDevice.h>


int
main()
{
	int failed = 0;
	if (!(kanso_signal_order(40, 90) < 0))
		failed = 1;
	if (!(kanso_signal_order(90, 40) > 0))
		failed = 1;
	if (kanso_signal_order(40, 40) != 0)
		failed = 1;
	if (kanso_signal_percent(40) != 60)
		failed = 1;
	if (kanso_signal_percent(90) != 10)
		failed = 1;
	if (kanso_signal_percent(0) != 0)
		failed = 1;
	if (kanso_signal_percent(100) != 0)
		failed = 1;
	if (kanso_signal_percent(255) != 0)
		failed = 1;
	if (failed) {
		fprintf(stderr, "signal_order_test: failed\n");
		return 1;
	}
	printf("signal_order_test: ok\n");
	return 0;
}
