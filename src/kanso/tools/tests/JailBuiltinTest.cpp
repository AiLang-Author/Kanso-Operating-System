#include "jail_builtin.h"

#include <gtest/gtest.h>

using kanso::jail::CatalogWithVSCode;

namespace {

const std::string kHeader = "# kanso sandbox catalog\n";
const std::string kRow = "vscode\t/usr/lib/kanso/vscode/kanso-vscode-window"
	"\t/data/sandboxes/vscode\n";

}  // namespace

TEST(JailBuiltin, AddsTheRowAndKeepsTheRest) {
	std::string rest = kHeader + "depot\t/usr/bin/Depot\t/data/sandboxes/depot\n"
		"iceweasel\t@\t/users/a/Downloads\t/root/Downloads\trw\n";
	std::string out;
	EXPECT_TRUE(CatalogWithVSCode(rest, &out));
	EXPECT_EQ(out, rest + kRow);
}

TEST(JailBuiltin, LeavesARowInitWrote) {
	std::string out = "same";
	EXPECT_FALSE(CatalogWithVSCode(kHeader + kRow, &out));
	EXPECT_EQ(out, "same");
}

TEST(JailBuiltin, ALongerNameIsAnotherRow) {
	std::string out;
	EXPECT_TRUE(CatalogWithVSCode(
		kHeader + "vscode_x\t/usr/bin/x\t/data/sandboxes/vscode_x\n", &out));
}

TEST(JailBuiltin, DoesNotTouchAnUnfinishedCatalog) {
	std::string out;
	EXPECT_FALSE(CatalogWithVSCode("", &out));
	EXPECT_FALSE(CatalogWithVSCode("depot\t/usr/bin/Depot\t/data", &out));
	EXPECT_FALSE(CatalogWithVSCode(kHeader + "depot\t/usr/bin", &out));
}
