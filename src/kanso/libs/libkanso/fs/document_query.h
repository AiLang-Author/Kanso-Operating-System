// One attribute comparison from a BQuery predicate.
#ifndef KANSO_FS_DOCUMENT_QUERY_H
#define KANSO_FS_DOCUMENT_QUERY_H

#include <stddef.h>
#include <string>

namespace kanso {
namespace fs {

struct DocumentQuery {
	std::string attr;
	std::string op;
	std::string value;
};

// True when the text is one comparison, optionally in parentheses.
bool document_query_parts(const char* text, size_t length, DocumentQuery* out);

}  // namespace fs
}  // namespace kanso

#endif  // KANSO_FS_DOCUMENT_QUERY_H
