// BHttpSession on libcurl. The Haiku socket and parser stack is not used.
// Linux already provides the HTTP transfer.

#include <HttpRequest.h>
#include <HttpResult.h>
#include <HttpSession.h>
#include <NetServicesDefs.h>

#include <DataIO.h>
#include <HttpFields.h>
#include <Message.h>
#include <Messenger.h>
#include <Url.h>

#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <curl/curl.h>


namespace BPrivate {
namespace Network {

struct HttpResultPrivate {
	int32				id;
	std::mutex			mu;
	BHttpStatus			status;
	BHttpFields			fields;
	BHttpBody			body;
	bool				hasStatus;
	bool				hasFields;
	bool				hasBody;
	bool				completed;
	std::atomic<bool>	cancel;

	HttpResultPrivate()
		:
		id(0),
		hasStatus(false),
		hasFields(false),
		hasBody(false),
		completed(false),
		cancel(false)
	{
	}
};

}  // namespace Network
}  // namespace BPrivate


using namespace BPrivate::Network;


namespace BPrivate::Network::UrlEventData {
const char* Id = "url:identifier";
const char* HostName = "url:hostname";
const char* NumBytes = "url:numbytes";
const char* TotalBytes = "url:totalbytes";
const char* Success = "url:success";
const char* DebugType = "url:debugtype";
const char* DebugMessage = "url:debugmessage";
const char* HttpStatusCode = "url:httpstatuscode";
const char* SSLCertificate = "url:sslcertificate";
const char* SSLMessage = "url:sslmessage";
const char* HttpRedirectUrl = "url:httpredirecturl";
}


struct RequestData {
	BUrl						url;
	BHttpMethod					method;
	BHttpFields					fields;
	std::string					body;
	BString						mimeType;
	std::optional<BHttpAuthentication> authentication;
	uint8						maxRedirections;
	bool						stopOnError;
	bigtime_t					timeout;

	RequestData()
		:
		method(BHttpMethod::Get),
		maxRedirections(5),
		stopOnError(false),
		timeout(0)
	{
	}
};


static std::string_view
VerbName(BHttpMethod::Verb verb)
{
	switch (verb) {
		case BHttpMethod::Get:
			return "GET";
		case BHttpMethod::Head:
			return "HEAD";
		case BHttpMethod::Post:
			return "POST";
		case BHttpMethod::Put:
			return "PUT";
		case BHttpMethod::Delete:
			return "DELETE";
		case BHttpMethod::Connect:
			return "CONNECT";
		case BHttpMethod::Options:
			return "OPTIONS";
		case BHttpMethod::Trace:
			return "TRACE";
	}
	return "GET";
}


static bool
SameVerb(std::string_view text, std::string_view verb)
{
	if (text.size() != verb.size())
		return false;
	for (size_t i = 0; i < text.size(); i++) {
		char a = text[i];
		char b = verb[i];
		if (a >= 'a' && a <= 'z')
			a = (char)(a - 'a' + 'A');
		if (b >= 'a' && b <= 'z')
			b = (char)(b - 'a' + 'A');
		if (a != b)
			return false;
	}
	return true;
}


// #pragma mark - BHttpMethod


BHttpMethod::BHttpMethod(Verb verb) noexcept
	:
	fMethod(verb)
{
}


BHttpMethod::BHttpMethod(const std::string_view& method)
{
	if (method.empty())
		throw InvalidMethod(__PRETTY_FUNCTION__, BString());
	for (char c : method) {
		if (c <= 32 || c == 127)
			throw InvalidMethod(__PRETTY_FUNCTION__, BString(method.data(), (int32)method.size()));
	}
	const Verb verbs[] = { Get, Head, Post, Put, Delete, Connect, Options, Trace };
	for (Verb verb : verbs) {
		if (SameVerb(method, VerbName(verb))) {
			fMethod = verb;
			return;
		}
	}
	fMethod = BString(method.data(), (int32)method.size());
}


BHttpMethod::BHttpMethod(const BHttpMethod& other) = default;
BHttpMethod::BHttpMethod(BHttpMethod&& other) noexcept = default;
BHttpMethod::~BHttpMethod() = default;
BHttpMethod& BHttpMethod::operator=(const BHttpMethod& other) = default;
BHttpMethod& BHttpMethod::operator=(BHttpMethod&& other) noexcept = default;


bool
BHttpMethod::operator==(const Verb& other) const noexcept
{
	const Verb* verb = std::get_if<Verb>(&fMethod);
	return verb != NULL && *verb == other;
}


bool
BHttpMethod::operator!=(const Verb& other) const noexcept
{
	return !(*this == other);
}


const std::string_view
BHttpMethod::Method() const noexcept
{
	if (const Verb* verb = std::get_if<Verb>(&fMethod))
		return VerbName(*verb);
	return std::string_view(std::get<BString>(fMethod).String());
}


BHttpMethod::InvalidMethod::InvalidMethod(const char* origin, BString input)
	:
	BError(origin),
	input(std::move(input))
{
}


const char*
BHttpMethod::InvalidMethod::Message() const noexcept
{
	return "invalid HTTP method";
}


BString
BHttpMethod::InvalidMethod::DebugMessage() const
{
	BString message = BError::DebugMessage();
	message << " " << input;
	return message;
}


// #pragma mark - BHttpRequest


struct BHttpRequest::Data : RequestData {
};


BHttpRequest::BHttpRequest()
	:
	fData(new Data)
{
}


BHttpRequest::BHttpRequest(const BUrl& url)
	:
	fData(new Data)
{
	fData->url = url;
}


BHttpRequest::BHttpRequest(BHttpRequest&& other) noexcept
	:
	fData(std::move(other.fData))
{
}


BHttpRequest::~BHttpRequest() = default;


BHttpRequest&
BHttpRequest::operator=(BHttpRequest&& other) noexcept
{
	fData = std::move(other.fData);
	return *this;
}


bool
BHttpRequest::IsEmpty() const noexcept
{
	return fData == NULL || fData->url.UrlString().IsEmpty();
}


const BHttpAuthentication*
BHttpRequest::Authentication() const noexcept
{
	if (fData == NULL || !fData->authentication.has_value())
		return NULL;
	return &fData->authentication.value();
}


const BHttpFields&
BHttpRequest::Fields() const noexcept
{
	return fData->fields;
}


uint8
BHttpRequest::MaxRedirections() const noexcept
{
	return fData->maxRedirections;
}


const BHttpMethod&
BHttpRequest::Method() const noexcept
{
	return fData->method;
}


const BHttpRequest::Body*
BHttpRequest::RequestBody() const noexcept
{
	return NULL;
}


bool
BHttpRequest::StopOnError() const noexcept
{
	return fData->stopOnError;
}


bigtime_t
BHttpRequest::Timeout() const noexcept
{
	return fData->timeout;
}


const BUrl&
BHttpRequest::Url() const noexcept
{
	return fData->url;
}


void
BHttpRequest::SetAuthentication(const BHttpAuthentication& authentication)
{
	fData->authentication = authentication;
}


void
BHttpRequest::SetFields(const BHttpFields& fields)
{
	fData->fields = fields;
}


void
BHttpRequest::SetMaxRedirections(uint8 maxRedirections)
{
	fData->maxRedirections = maxRedirections;
}


void
BHttpRequest::SetMethod(const BHttpMethod& method)
{
	fData->method = method;
}


void
BHttpRequest::SetRequestBody(std::unique_ptr<BDataIO> input, BString mimeType,
	std::optional<off_t> size)
{
	// Copy now. Callers may wrap a buffer that dies when this function returns.
	fData->body.clear();
	if (input != NULL) {
		char buffer[4096];
		for (;;) {
			ssize_t got = input->Read(buffer, sizeof(buffer));
			if (got <= 0)
				break;
			fData->body.append(buffer, (size_t)got);
		}
	}
	fData->mimeType = mimeType;
	(void)size;
}


void
BHttpRequest::SetStopOnError(bool stopOnError)
{
	fData->stopOnError = stopOnError;
}


void
BHttpRequest::SetTimeout(bigtime_t timeout)
{
	fData->timeout = timeout;
}


void
BHttpRequest::SetUrl(const BUrl& url)
{
	fData->url = url;
}


void
BHttpRequest::ClearAuthentication() noexcept
{
	if (fData != NULL)
		fData->authentication.reset();
}


std::unique_ptr<BDataIO>
BHttpRequest::ClearRequestBody() noexcept
{
	if (fData != NULL) {
		fData->body.clear();
		fData->mimeType = "";
	}
	return std::unique_ptr<BDataIO>();
}


BString
BHttpRequest::HeaderToString() const
{
	BString header;
	std::string_view method = Method().Method();
	header.Append(method.data(), (int32)method.size());
	header << " " << fData->url.UrlString() << "\r\n";
	for (BHttpFields::ConstIterator it = fData->fields.begin(); it != fData->fields.end(); ++it) {
		std::string_view name = it->Name();
		std::string_view value = it->Value();
		header.Append(name.data(), (int32)name.size());
		header << ": ";
		header.Append(value.data(), (int32)value.size());
		header << "\r\n";
	}
	return header;
}


bool
BHttpRequest::RewindBody() noexcept
{
	return true;
}


void
BHttpRequest::SerializeHeaderTo(HttpBuffer&) const
{
}


// #pragma mark - BHttpResult


BHttpResult::BHttpResult(std::shared_ptr<HttpResultPrivate> data)
	:
	fData(std::move(data))
{
}


BHttpResult::BHttpResult(BHttpResult&& other) noexcept = default;
BHttpResult::~BHttpResult() = default;


BHttpResult&
BHttpResult::operator=(BHttpResult&& other) noexcept
{
	fData = std::move(other.fData);
	return *this;
}


const BHttpStatus&
BHttpResult::Status() const
{
	return fData->status;
}


const BHttpFields&
BHttpResult::Fields() const
{
	return fData->fields;
}


BHttpBody&
BHttpResult::Body() const
{
	return fData->body;
}


bool BHttpResult::HasStatus() const { return fData->hasStatus; }
bool BHttpResult::HasFields() const { return fData->hasFields; }
bool BHttpResult::HasBody() const { return fData->hasBody; }
bool BHttpResult::IsCompleted() const { return fData->completed; }
int32 BHttpResult::Identity() const { return fData->id; }


BHttpStatusClass
BHttpStatus::StatusClass() const noexcept
{
	if (code < 100 || code > 599)
		return BHttpStatusClass::Invalid;
	return (BHttpStatusClass)((code / 100) * 100);
}


BHttpStatusCode
BHttpStatus::StatusCode() const noexcept
{
	switch (code) {
		case 100: return BHttpStatusCode::Continue;
		case 101: return BHttpStatusCode::SwitchingProtocols;
		case 200: return BHttpStatusCode::Ok;
		case 201: return BHttpStatusCode::Created;
		case 202: return BHttpStatusCode::Accepted;
		case 203: return BHttpStatusCode::NonAuthoritativeInformation;
		case 204: return BHttpStatusCode::NoContent;
		case 205: return BHttpStatusCode::ResetContent;
		case 206: return BHttpStatusCode::PartialContent;
		case 300: return BHttpStatusCode::MultipleChoice;
		case 301: return BHttpStatusCode::MovedPermanently;
		case 302: return BHttpStatusCode::Found;
		case 303: return BHttpStatusCode::SeeOther;
		case 304: return BHttpStatusCode::NotModified;
		case 305: return BHttpStatusCode::UseProxy;
		case 307: return BHttpStatusCode::TemporaryRedirect;
		case 308: return BHttpStatusCode::PermanentRedirect;
		case 400: return BHttpStatusCode::BadRequest;
		case 401: return BHttpStatusCode::Unauthorized;
		case 402: return BHttpStatusCode::PaymentRequired;
		case 403: return BHttpStatusCode::Forbidden;
		case 404: return BHttpStatusCode::NotFound;
		case 405: return BHttpStatusCode::MethodNotAllowed;
		case 406: return BHttpStatusCode::NotAcceptable;
		case 407: return BHttpStatusCode::ProxyAuthenticationRequired;
		case 408: return BHttpStatusCode::RequestTimeout;
		case 409: return BHttpStatusCode::Conflict;
		case 410: return BHttpStatusCode::Gone;
		case 411: return BHttpStatusCode::LengthRequired;
		case 412: return BHttpStatusCode::PreconditionFailed;
		case 413: return BHttpStatusCode::RequestEntityTooLarge;
		case 414: return BHttpStatusCode::RequestUriTooLarge;
		case 415: return BHttpStatusCode::UnsupportedMediaType;
		case 416: return BHttpStatusCode::RequestedRangeNotSatisfiable;
		case 417: return BHttpStatusCode::ExpectationFailed;
		case 500: return BHttpStatusCode::InternalServerError;
		case 501: return BHttpStatusCode::NotImplemented;
		case 502: return BHttpStatusCode::BadGateway;
		case 503: return BHttpStatusCode::ServiceUnavailable;
		case 504: return BHttpStatusCode::GatewayTimeout;
		default:
			return BHttpStatusCode::Unknown;
	}
}


// #pragma mark - curl transfer


struct Transfer {
	std::shared_ptr<HttpResultPrivate>	result;
	std::shared_ptr<BBorrow<BDataIO> >	target;
	BMessenger							observer;
	bool								sawStatus;
};


static void
Post(const Transfer& transfer, uint32 what, bool success, bool withStatus)
{
	if (!transfer.observer.IsValid())
		return;
	BMessage message(what);
	message.AddInt32(UrlEventData::Id, transfer.result->id);
	if (what == UrlEvent::RequestCompleted)
		message.AddBool(UrlEventData::Success, success);
	if (withStatus)
		message.AddInt16(UrlEventData::HttpStatusCode, transfer.result->status.code);
	transfer.observer.SendMessage(&message);
}


static size_t
WriteBody(char* buffer, size_t size, size_t count, void* user)
{
	Transfer* transfer = static_cast<Transfer*>(user);
	if (transfer->result->cancel.load())
		return 0;
	size_t bytes = size * count;
	if (transfer->target != NULL && transfer->target->HasValue()) {
		ssize_t wrote = (*(*transfer->target)).Write(buffer, bytes);
		if (wrote < 0 || (size_t)wrote != bytes)
			return 0;
	}
	transfer->result->hasBody = true;
	return bytes;
}


static size_t
ReadHeader(char* buffer, size_t size, size_t count, void* user)
{
	Transfer* transfer = static_cast<Transfer*>(user);
	if (transfer->result->cancel.load())
		return 0;
	size_t bytes = size * count;
	std::string line(buffer, bytes);
	while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
		line.pop_back();
	if (line.empty())
		return bytes;

	if (line.compare(0, 5, "HTTP/") == 0) {
		// A new status line starts the headers of this response.
		transfer->result->fields.MakeEmpty();
		transfer->result->hasFields = false;
		const char* codeStart = strchr(line.c_str(), ' ');
		if (codeStart != NULL) {
			int code = atoi(codeStart + 1);
			const char* text = strchr(codeStart + 1, ' ');
			transfer->result->status.code = (int16)code;
			transfer->result->status.text = text != NULL ? text + 1 : "";
			transfer->result->hasStatus = true;
			if (!transfer->sawStatus) {
				transfer->sawStatus = true;
				Post(*transfer, UrlEvent::HttpStatus, true, true);
			}
		}
		return bytes;
	}

	size_t colon = line.find(':');
	if (colon == std::string::npos)
		return bytes;
	std::string name = line.substr(0, colon);
	std::string value = line.substr(colon + 1);
	while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
		value.erase(value.begin());
	try {
		transfer->result->fields.AddField(name, value);
		transfer->result->hasFields = true;
	} catch (const BError&) {
		// Skip a header the field list rejects.
	}
	return bytes;
}


static int
AbortCheck(void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
	Transfer* transfer = static_cast<Transfer*>(user);
	return transfer->result->cancel.load() ? 1 : 0;
}


static void
Perform(RequestData request, std::shared_ptr<HttpResultPrivate> result,
	std::shared_ptr<BBorrow<BDataIO> > target, BMessenger observer)
{
	Transfer transfer;
	transfer.result = result;
	transfer.target = target;
	transfer.observer = observer;
	transfer.sawStatus = false;

	bool ok = false;
	CURL* curl = curl_easy_init();
	curl_slist* headers = NULL;
	if (curl != NULL) {
		std::string url(request.url.UrlString().String());
		curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
		std::string method(request.method.Method());
		curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
		curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
		curl_easy_setopt(curl, CURLOPT_MAXREDIRS, (long)request.maxRedirections);
		curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
		if (request.timeout > 0)
			curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, (long)(request.timeout / 1000));

		bool sawType = false;
		for (BHttpFields::ConstIterator it = request.fields.begin();
			it != request.fields.end(); ++it) {
			std::string_view name = it->Name();
			std::string_view value = it->Value();
			if (SameVerb(name, "content-type"))
				sawType = true;
			std::string line(name.data(), name.size());
			line += ": ";
			line.append(value.data(), value.size());
			headers = curl_slist_append(headers, line.c_str());
		}
		if (!request.mimeType.IsEmpty() && !sawType) {
			std::string line("Content-Type: ");
			line += request.mimeType.String();
			headers = curl_slist_append(headers, line.c_str());
		}
		if (headers != NULL)
			curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

		if (!request.body.empty()) {
			curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.body.data());
			curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)request.body.size());
		}
		if (request.authentication.has_value()) {
			std::string user = request.authentication->username.String();
			user += ":";
			user += request.authentication->password.String();
			curl_easy_setopt(curl, CURLOPT_USERPWD, user.c_str());
		}

		curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteBody);
		curl_easy_setopt(curl, CURLOPT_WRITEDATA, &transfer);
		curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, ReadHeader);
		curl_easy_setopt(curl, CURLOPT_HEADERDATA, &transfer);
		curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, AbortCheck);
		curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &transfer);
		curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);

		CURLcode rc = curl_easy_perform(curl);
		ok = rc == CURLE_OK && !result->cancel.load();
		if (ok && request.stopOnError && result->status.code >= 400)
			ok = false;
		curl_easy_cleanup(curl);
	}
	curl_slist_free_all(headers);

	// Hand the body buffer back before the window looks at it.
	transfer.target.reset();
	result->completed = true;
	Post(transfer, UrlEvent::RequestCompleted, ok, false);
}


// #pragma mark - BHttpSession


class BHttpSession::Impl {
public:
	std::mutex												mu;
	std::map<int32, std::shared_ptr<HttpResultPrivate> >	live;
	std::vector<std::thread>								threads;
	std::atomic<int32>										nextId;
	size_t													maxPerHost;
	size_t													maxHosts;

	Impl()
		:
		nextId(1),
		maxPerHost(8),
		maxHosts(32)
	{
		curl_global_init(CURL_GLOBAL_DEFAULT);
	}

	~Impl()
	{
		std::vector<std::thread> joining;
		{
			std::lock_guard<std::mutex> lock(mu);
			for (auto it = live.begin(); it != live.end(); ++it)
				it->second->cancel.store(true);
			joining.swap(threads);
		}
		for (size_t i = 0; i < joining.size(); i++) {
			if (joining[i].joinable())
				joining[i].join();
		}
	}
};


BHttpSession::BHttpSession()
	:
	fImpl(std::make_shared<Impl>())
{
}


BHttpSession::BHttpSession(const BHttpSession&) noexcept = default;
BHttpSession::~BHttpSession() noexcept = default;
BHttpSession& BHttpSession::operator=(const BHttpSession&) noexcept = default;


BHttpResult
BHttpSession::Execute(BHttpRequest&& request, BBorrow<BDataIO> target, BMessenger observer)
{
	auto result = std::make_shared<HttpResultPrivate>();
	result->id = fImpl->nextId.fetch_add(1);
	auto borrow = std::make_shared<BBorrow<BDataIO> >(std::move(target));
	RequestData data;
	if (request.fData != NULL)
		data = std::move(*request.fData);

	std::weak_ptr<Impl> weak = fImpl;
	{
		std::lock_guard<std::mutex> lock(fImpl->mu);
		fImpl->live[result->id] = result;
		fImpl->threads.emplace_back([weak, data = std::move(data), result, borrow, observer]() mutable {
			Perform(std::move(data), result, borrow, observer);
			std::shared_ptr<Impl> impl = weak.lock();
			if (impl != NULL) {
				std::lock_guard<std::mutex> lock(impl->mu);
				impl->live.erase(result->id);
			}
		});
	}
	return BHttpResult(result);
}


void
BHttpSession::Cancel(int32 identifier)
{
	std::lock_guard<std::mutex> lock(fImpl->mu);
	auto it = fImpl->live.find(identifier);
	if (it != fImpl->live.end())
		it->second->cancel.store(true);
}


void
BHttpSession::Cancel(const BHttpResult& request)
{
	Cancel(request.Identity());
}


void
BHttpSession::SetMaxConnectionsPerHost(size_t maxConnections)
{
	fImpl->maxPerHost = maxConnections;
}


void
BHttpSession::SetMaxHosts(size_t maxConnections)
{
	fImpl->maxHosts = maxConnections;
}
