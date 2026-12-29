// Process entry. The service lives in the static library so the link probe
// can see it.
extern int filepicker_main();

int
main()
{
	return filepicker_main();
}
