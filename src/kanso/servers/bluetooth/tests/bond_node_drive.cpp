#include "BondStore.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <kanso/SystemSettings.h>

#include <fstream>
#include <string>


static int
fail(const char* text)
{
	fprintf(stderr, "bond_node_drive: %s\n", text);
	return 1;
}


static int
prepare(const char* dir)
{
	if (mkdir(dir, 0700) != 0 && errno != EEXIST)
		return fail("mkdir");
	return 0;
}


// The helper path does not exist. That is an error, not a missing row,
// and it must not end this process.
static int
missing()
{
	std::string value;
	std::string error;
	kanso::SettingsAnswer answer = kanso::SystemSettings::Get(
		"system", "bluetooth", "settings", &value, &error);
	if (answer == kanso::SettingsAnswer::kNone)
		return fail("missing helper looked like no row");
	if (answer != kanso::SettingsAnswer::kError)
		return fail("missing helper was not an error");
	printf("bond_node_drive: missing\n");
	return 0;
}


// The database cannot be read. Defaults and a new pairing must not be saved.
static int
hold(const char* dir)
{
	if (prepare(dir) != 0)
		return 1;
	BondStore store(dir);
	store.Load();
	AdapterDefaults defaults;
	defaults.name = "Standard";
	defaults.powered = true;
	if (store.SetDefaults(defaults) == B_OK)
		return fail("defaults were saved while the database was down");
	Bond bond;
	bond.address = "00:11:22:AA:BB:CC";
	bond.name = "New";
	memset(bond.key, 1, sizeof(bond.key));
	if (store.Put(bond) == B_OK)
		return fail("a bond was saved while the database was down");
	printf("bond_node_drive: held\n");
	return 0;
}


// A later start, with the database up, still has the pairing and the name.
static int
see(const char* dir)
{
	if (prepare(dir) != 0)
		return 1;
	BondStore store(dir);
	store.Load();
	Bond back;
	if (!store.Find("00:11:22:AA:BB:CC", &back))
		return fail("pairing was missing after the database returned");
	if (back.key[1] != 7)
		return fail("pairing changed while the database was down");
	if (store.Defaults().powered)
		return fail("adapter power changed while the database was down");
	if (store.Defaults().name != "Desk")
		return fail("adapter name changed while the database was down");
	printf("bond_node_drive: saw\n");
	return 0;
}


int
main(int argc, char** argv)
{
	if (argc == 2 && strcmp(argv[1], "missing") == 0)
		return missing();
	if (argc == 3 && strcmp(argv[1], "hold") == 0)
		return hold(argv[2]);
	if (argc == 3 && strcmp(argv[1], "see") == 0)
		return see(argv[2]);
	if (argc != 2)
		return fail("usage: bond_node_drive <directory>");
	const char* dir = argv[1];
	if (mkdir(dir, 0700) != 0)
		return fail("mkdir");

	const char* address = "00:11:22:AA:BB:CC";
	std::string bondPath = std::string(dir) + "/" + address;
	std::string settingsPath = std::string(dir) + "/settings";
	{
		std::ofstream bond(bondPath);
		bond << "name=Pad key=00\n"
			<< "key=00070e151c232a31383f464d545b6269\n"
			<< "key_type=4\n"
			<< "pin_length=0\n"
			<< "parser=256\n"
			<< "vendor=1118\n"
			<< "product=0\n"
			<< "version=0\n"
			<< "country=0\n"
			<< "subclass=0\n"
			<< "descriptor=0102ff\n"
			<< "note=kept\n";
		std::ofstream settings(settingsPath);
		settings << "powered=0\nconnectable=1\npairable=1\n"
			<< "discoverable=0\nssp=1\nle=1\nsecure=1\n"
			<< "name=Desk\nmajor=1\nminor=1\n";
	}

	{
		BondStore store(dir);
		store.Load();
		Bond back;
		if (!store.Find(address, &back))
			return fail("import did not load the bond");
		if (back.name != "Pad key=00")
			return fail("name");
		if (back.key[1] != 7 || back.vendor != 1118)
			return fail("fields");
		if (back.descriptor.size() != 3 || back.descriptor[2] != 0xff)
			return fail("descriptor");
		if (store.Defaults().powered || store.Defaults().name != "Desk")
			return fail("settings");
	}
	if (access(bondPath.c_str(), F_OK) == 0)
		return fail("bond file was not deleted after import");
	if (access(settingsPath.c_str(), F_OK) == 0)
		return fail("settings file was not deleted after import");

	{
		BondStore again(dir);
		again.Load();
		Bond back;
		if (!again.Find(address, &back))
			return fail("node did not survive a new store");
		again.Remove(address);
	}
	{
		BondStore gone(dir);
		gone.Load();
		if (!gone.All().empty())
			return fail("remove left the bond");
		if (gone.Defaults().name != "Desk")
			return fail("settings node was removed with the bond");
	}
	printf("bond_node_drive: ok\n");
	return 0;
}
