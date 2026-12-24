/*
 * One-shot account helper. The window writes lines on stdin. The helper
 * answers ok or no. Passwords stay in that pipe.
 */
#ifndef KANSO_USERS_ACCOUNTS_H
#define KANSO_USERS_ACCOUNTS_H


#include <string>
#include <vector>


struct AccountRow {
	std::string		name;
	bool			admin;
};


struct AccountStatus {
	bool			ok;
	std::string		name;
	bool			admin;
	bool			setup;
};


namespace Accounts {

AccountStatus		Status();
bool				List(std::vector<AccountRow>* rows);
bool				Add(const char* name, const char* password);
bool				Remove(const char* name);
bool				SetLower(const char* name, const char* password);
bool				SetOwn(const char* current, const char* password);
bool				SetTools(const char* mode, const char* password);
bool				Finish(const char* name, const char* password);

}


#endif
