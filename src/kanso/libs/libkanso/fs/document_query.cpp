// Parses one attribute comparison from a BQuery predicate, for the document
// index in query_scan.cpp.
#include "fs/document_query.h"

#include <string.h>

#include <cctype>
#include <utility>
#include <string>

namespace kanso {
namespace fs {

namespace {

bool
is_delim(char c)
{
	return c == '\0' || std::isspace(static_cast<unsigned char>(c))
		|| c == ')' || c == '&' || c == '|' || c == '!'
		|| c == '=' || c == '<' || c == '>';
}

bool
has_glob(const std::string& value)
{
	return value.find_first_of("*?[") != std::string::npos;
}

bool
is_bare_number(const std::string& token)
{
	if (token.empty())
		return false;
	if (token.find_first_not_of("-0123456789xXabcdefABCDEF") != std::string::npos)
		return false;
	return token.find_first_of("0123456789") != std::string::npos;
}

struct SimpleQuery {
	std::string attr;
	std::string op;
	std::string value;
	bool equality = false;
};

// One comparison, optionally wrapped in parentheses. False means the
// caller should use the xattr walk: AND/OR/NOT, globs, numbers, and the
// stat fields name, size, and last_modified.
bool
parse_simple_query(const char* text, size_t length, SimpleQuery* out)
{
	if (text == nullptr || out == nullptr || length == 0)
		return false;
	size_t index = 0;
	auto skip = [&]() {
		while (index < length
			&& std::isspace(static_cast<unsigned char>(text[index])))
			index++;
	};
	auto starts = [&](const char* token) {
		size_t n = strlen(token);
		if (index + n > length)
			return false;
		return memcmp(text + index, token, n) == 0;
	};
	auto eat = [&](const char* token) {
		skip();
		if (!starts(token))
			return false;
		index += strlen(token);
		return true;
	};

	int depth = 0;
	while (eat("("))
		depth++;
	skip();
	size_t start = index;
	while (index < length && !is_delim(text[index]))
		index++;
	if (index == start)
		return false;
	std::string attr(text + start, index - start);

	std::string op;
	bool equality = false;
	if (eat("==") || eat("=")) {
		op = "=";
		equality = true;
	} else if (eat("!=")) {
		op = "!=";
	} else if (eat("<=")) {
		op = "<=";
	} else if (eat(">=")) {
		op = ">=";
	} else if (eat("<")) {
		op = "<";
	} else if (eat(">")) {
		op = ">";
	} else {
		return false;
	}

	skip();
	if (index >= length)
		return false;
	std::string value;
	if (text[index] == '"') {
		index++;
		while (index < length && text[index] != '"') {
			if (text[index] == '\\' && index + 1 < length)
				index++;
			value += text[index++];
		}
		if (index >= length || text[index] != '"')
			return false;
		index++;
	} else {
		start = index;
		while (index < length && !is_delim(text[index]))
			index++;
		if (index == start)
			return false;
		value.assign(text + start, index - start);
		if (is_bare_number(value))
			return false;
	}

	while (depth > 0) {
		if (!eat(")"))
			return false;
		depth--;
	}
	skip();
	if (index != length)
		return false;
	if (attr == "name" || attr == "size" || attr == "last_modified")
		return false;
	if (has_glob(value))
		return false;

	out->attr = std::move(attr);
	out->op = std::move(op);
	out->value = std::move(value);
	out->equality = equality;
	return true;
}

}  // namespace


bool
document_query_parts(const char* text, size_t length, DocumentQuery* out)
{
	if (out == nullptr)
		return false;
	SimpleQuery simple;
	if (!parse_simple_query(text, length, &simple))
		return false;
	out->attr = std::move(simple.attr);
	out->op = std::move(simple.op);
	out->value = std::move(simple.value);
	return true;
}

}  // namespace fs
}  // namespace kanso
