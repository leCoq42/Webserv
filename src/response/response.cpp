#include "response.hpp"
#include "cgi.hpp"
#include "defines.hpp"
#include "dir_listing.hpp"
#include <algorithm>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

Response::Response(std::shared_ptr<Request> request, const TargetResolver &resolver, int port, std::shared_ptr<Log> log):
	_log(log), _request(request), _contentType(""), _body(""), _contentLength(0), _responseString(""),
	_resolver(&resolver), _resolution(), _finalPath(""), _cgi(nullptr), _complete(false), _port(port)
{
	try {
		if (!_request->isValid()) {
			// e.g. ".." must not reach Target resolution
			_body = get_error_body(static_cast<int>(statusCode::BAD_REQUEST), "Bad Request.");
			buildResponse(static_cast<int>(statusCode::BAD_REQUEST), "Bad Request", false);
		}
		else {
			_resolution = _resolver->resolve(port, _request->get_host(), _request->get_requestMethod(), _request->get_requestPath().string());
			_finalPath = _resolution.path;
			if (_resolution.kind == Resolution::Kind::Redirect)
				buildResponse(_resolution.status, statusCodeMap.at(static_cast<statusCode>(_resolution.status)), false);
			else if (_resolution.kind == Resolution::Kind::Refused) {
				const std::string &reason = statusCodeMap.at(static_cast<statusCode>(_resolution.status));
				_body = get_error_body(_resolution.status, reason + ".");
				buildResponse(_resolution.status, reason, false);
			}
			else
				handleRequest();
		}
	}
	catch (const std::exception &e) { // e.g. std::filesystem ENAMETOOLONG on an over-long path segment
		_log->logError(e.what());
		_body = get_error_body(static_cast<int>(statusCode::INTERNAL_SERVER_ERROR), "Internal Server Error.");
		buildResponse(static_cast<int>(statusCode::INTERNAL_SERVER_ERROR), "Internal Server Error", false);
	}
	#ifdef DEBUG
	printResponse();
	#endif
}

Response::Response(int error_code, std::string error_description, const TargetResolver &resolver, int port, std::shared_ptr<Log> log) :
	_log(log), _request(nullptr), _contentType("text/html"), _body(""), _contentLength(0), _responseString(""),
	_resolver(&resolver), _resolution(), _finalPath(""), _cgi(nullptr), _complete(false), _port(port)
{
	_body = get_error_body(error_code, error_description);
	buildResponse(error_code, error_description, false);
	#ifdef DEBUG
	printResponse();
	#endif

}

Response::~Response() {}

Response::Response(const Response &src):
	_log(src._log), _request(src._request), _contentType(src._contentType), _body(src._body), _contentLength(src._contentLength),
	_responseString(src._responseString), _resolver(src._resolver), _resolution(src._resolution),
	_finalPath(src._finalPath), _cgi(src._cgi), _complete(src._complete), _port(src._port)
{}

Response	&Response::operator=(const Response &rhs)
{
	Response temp(rhs);
	temp.swap(*this);
	return *this;
}

void	Response::swap(Response &lhs)
{
	std::swap(_log, lhs._log);
	std::swap(_request, lhs._request);
	std::swap(_contentType, lhs._contentType);
	std::swap(_body, lhs._body);
	std::swap(_contentLength, lhs._contentLength);
	std::swap(_responseString, lhs._responseString);
	std::swap(_resolver, lhs._resolver);
	std::swap(_resolution, lhs._resolution);
	std::swap(_finalPath, lhs._finalPath);
	std::swap(_cgi, lhs._cgi);
	std::swap(_complete, lhs._complete);
	std::swap(_port, lhs._port);
}

std::string	Response::get_error_body(int error_code, std::string error_description)
{
	std::optional<std::filesystem::path> error_page;

	error_page = _resolver->errorPage(_port, _request ? _request->get_host() : "", error_code);
	if (error_page)
		return (readFileToBody(*error_page));
	return (standard_error(error_code, error_description));
}

void	Response::handleRequest()
{
	std::string request_method = _request->get_requestMethod();
	try {
		if (request_method == "GET")
			handleGetRequest();
		else if (request_method == "POST")
			handlePostRequest();
		else if (request_method == "DELETE")
			handleDeleteRequest();
		else
		{
			_body = get_error_body(static_cast<int>(statusCode::METHOD_NOT_ALLOWED), "Method not allowed.");
			buildResponse(static_cast<int>(statusCode::METHOD_NOT_ALLOWED),
						"Method Not Allowed", false);
		}
	}
	catch (const std::exception &e) {
		_body = get_error_body(static_cast<int>(statusCode::INTERNAL_SERVER_ERROR), "Internal Server Error.");
		buildResponse(static_cast<int>(statusCode::INTERNAL_SERVER_ERROR),
					"Internal Server Error", false);
	}
}

bool	Response::handleGetRequest()
{
	int status_code;

	status_code = 0;
	if (_resolution.kind == Resolution::Kind::Directory)
		_body = list_dir(_finalPath, _request->get_requestPath(), _request->get_referer(), status_code);
	else
	{
		std::unordered_map<std::string, std::string>::const_iterator it =
			contentTypes.find(_finalPath.extension());
		if (it == contentTypes.end())
		{
			_body = get_error_body(static_cast<int>(statusCode::OK), "Unsupported Media Type");
			buildResponse(static_cast<int>(statusCode::UNSUPPORTED_MEDIA_TYPE),
				  "Unsupported Media Type", false);
			return false;
		}
		_contentType = it->second;
		if (_resolution.kind == Resolution::Kind::CgiScript)
		{
			_cgi = std::make_shared<CGI>(_request, _finalPath, _resolution.interpreter, _log);
			if (_cgi->isComplete()) {
				_body = _cgi->get_result();
				_contentLength = _cgi->get_contentLength();
				buildResponse(static_cast<int>(statusCode::OK), "OK", true);
			}
			return true;
		}
		_body = readFileToBody(_finalPath);
		if (_body.empty())
		{
			_body = get_error_body(404, "File not found.");
			buildResponse(static_cast<int>(statusCode::NOT_FOUND), "Not Found", false);
			return true;
		}
	}
	if (!status_code)
		buildResponse(static_cast<int>(statusCode::OK), "OK", false);
	else
	{
		_body = get_error_body(404, "File not found.");
		buildResponse(status_code, "Not Found", false);
	}
	return true;
}

bool	Response::handlePostRequest()
{
	std::string requestContentType = _request->get_contentType();

	if (_resolution.kind == Resolution::Kind::CgiScript) {
		_cgi = std::make_shared<CGI>(_request, _finalPath, _resolution.interpreter, _log);
		if (_cgi->isComplete()) {
			_body = _cgi->get_result();
			_contentLength = _cgi->get_contentLength();
			buildResponse(static_cast<int>(statusCode::OK), "OK", true);
		}
		return true;
	}
	if (_resolution.kind == Resolution::Kind::File) {
		_body = get_error_body(static_cast<int>(statusCode::NO_CONTENT), "No Content.");
		buildResponse(static_cast<int>(statusCode::NO_CONTENT), "No Content", "");
		return true;
	}
	if (requestContentType == "multipart/form-data") {
		handle_multipart();
		return true;
	}
	buildResponse(static_cast<int>(statusCode::OK), "OK", false);
	return true;
}

bool	Response::handleDeleteRequest()
{
	if (std::remove(_finalPath.c_str()))
	{
		_body = get_error_body(static_cast<int>(204), "Delete.");
		buildResponse(static_cast<int>(204), "Delete.", "");
		return true;
	}
	_body = get_error_body(static_cast<int>(204), "Delete.");
	buildResponse(static_cast<int>(204), "Delete.", "");
	return false;
}

const std::string	Response::readFileToBody(std::filesystem::path path)
{
	std::string body;
	std::ifstream infile(path, std::ios::binary);

	if (!infile) {
		_log->logError(std::string("Error, invalid path: " + path.string()));
		return "";
	}
	infile.seekg(0, std::ios::end);
	body.resize(infile.tellg());
	infile.seekg(0, std::ios::beg);
	infile.read(&body[0], body.size());
	infile.close();
	return body;
}

void	Response::handle_multipart()
{
	statusCode	status = statusCode::OK;
	std::string	requestBody = _request->get_body();
	std::string	boundary = _request->get_boundary();
	bool		append = false;
	int			status_code = 0;

	std::vector<std::string> parts = split_multipart(requestBody, boundary);
	for (const std::string &part: parts) {
		if (part.empty())
			continue;

		size_t header_end = part.find(CRLFCRLF);
		if (header_end == std::string::npos)
			continue;

		std::string headers = part.substr(0, header_end);
		std::string content = part.substr(header_end + 4);
		
		std::transform(headers.begin(), headers.end(), headers.begin(), [](unsigned char c){ return std::tolower(c);} );

		size_t contentType = headers.find("content-type:");
		if (contentType == std::string::npos)
			continue;

		Resolution destination = _resolver->uploadDestination(_resolution, extract_filename(headers));
		if (destination.kind == Resolution::Kind::Refused) {
			status = static_cast<statusCode>(destination.status);
			_body = get_error_body(destination.status, statusCodeMap.at(status) + ".");
			break;
		}
		status = write_file(destination.path.string(), content, append);
		if (status != statusCode::OK)
			break;
		append = true;
		#ifdef DEBUG
		std::cout << "File Upload success!" << std::endl;
		std::cout << MSG_BORDER << MSG_BORDER << std::endl;
		#endif
		if (status == statusCode::OK)
			_body = list_dir(_finalPath, _request->get_requestPath(), _request->get_referer(), status_code);
		else
			_body = get_error_body(static_cast<int>(status), "File not found.");
	}
	buildResponse(static_cast<int>(status), statusCodeMap.at(status), false);
}

std::vector<std::string>	Response::split_multipart(std::string requestBody, std::string boundary)
{
	std::vector<std::string> parts;
	std::string fullBoundary = "--" + boundary;
	size_t pos = 0;

	while (pos < requestBody.size()) {
		size_t start = requestBody.find(fullBoundary, pos);
		if (start == std::string::npos)
			break;
		size_t end = requestBody.find(fullBoundary, start + fullBoundary.length());
		if (end  == std::string::npos)
			end = requestBody.size();
		parts.push_back(requestBody.substr(start + fullBoundary.length(), end - start - fullBoundary.length() - 2));
		pos = end;
	}
	return parts;
}

std::string	Response::extract_filename(const std::string &headers)
{
	size_t filename_pos = headers.find("filename=\"");

	if (filename_pos == std::string::npos)
				return "temp.txt";
	size_t filename_end = headers.find("\"", filename_pos + 10);
	return headers.substr(filename_pos + 10, filename_end - filename_pos - 10);
}

statusCode	Response::write_file(const std::string &path, const std::string &content, bool append)
{
	std::ofstream file;
	if (append)
		file.open(path, std::ios::binary | std::ios::app);
	else
		file.open(path, std::ios::binary);
	if (file.is_open()) {
		file.write(content.c_str(), content.length());
		file.close();
		return statusCode::OK;
	}
	else
		return statusCode::INTERNAL_SERVER_ERROR;
}

int	Response::continue_cgi()
{
	if (_cgi->isComplete() == true) {
		_body = _cgi->get_result();
		_contentLength = _cgi->get_contentLength();
		buildResponse(static_cast<int>(statusCode::OK), "OK", true);
		return (1);
	}
	// a CGI that closed stdin only raises POLLERR: the write then fails and the request gets 500
	if (_cgi->get_pollfdWrite().revents & (POLLOUT | POLLERR | POLLHUP)) {
		int result = _cgi->writeCGIfd();
		if (result == 2) {
			_cgi.reset();
			_body = get_error_body(static_cast<int>(statusCode::INTERNAL_SERVER_ERROR), "Internal Server Error.");
			buildResponse(static_cast<int>(statusCode::INTERNAL_SERVER_ERROR), "Internal Server Error", false);
			return (1);
		}
		if (result == 1)
			return (0);
	}
	if (_cgi->get_pollfdRead().revents & POLLIN || _cgi->get_pollfdRead().revents == POLLHUP || _cgi->get_pollfdRead().revents == POLLNVAL) {
		if (_cgi->readCGIfd()) {
			std::cerr << "cgi reading error" << std::endl;
			_body = get_error_body(static_cast<int>(statusCode::INTERNAL_SERVER_ERROR), "Internal Server Error.");
			buildResponse(static_cast<int>(statusCode::INTERNAL_SERVER_ERROR), "Internal Server Error", false);
		}
		return (1);
	}
	if (_cgi->isComplete() == true) {
		_body = _cgi->get_result();
		_contentLength = _cgi->get_contentLength();
		buildResponse(static_cast<int>(statusCode::OK), "OK", true);
		return (1);
	}
	return (0);
}

void	Response::buildResponse(int status, const std::string &message, bool isCGI)
{
	_responseString.append("HTTP/1.1 " + std::to_string(status) + " " + message +
							CRLF);
	if (_resolution.kind == Resolution::Kind::Redirect)
		_responseString.append("Location: " + _resolution.redirectTo + CRLF);
	if (isCGI) {
		_responseString.append("Content-Length: " + std::to_string(_contentLength) +
							CRLF);
		_responseString.append(_body);
	}
	else {
		if (_body.empty())
		{
			_responseString.append("Content-Length: 0" CRLFCRLF);
			_complete = true; // this was missing
			return;
		}
		else {
			_responseString.append("Content-Length: " + std::to_string(_body.length()) +
						  CRLF);
			_responseString.append("Content-Type: " + get_contentType() + CRLF);
			_responseString.append(CRLF + _body);
		}
	}
	_complete = true;
}

const std::string	&Response::get_response() const { return _responseString; }
const std::string	&Response::get_contentType() const { return _contentType; }
bool 				Response::isComplete() const { return _complete; }
const std::shared_ptr<CGI>	Response::get_cgi() {return _cgi;};

void Response::printResponse() {
	std::cout << MSG_BORDER << "[Response]" << MSG_BORDER << std::endl;
	std::cout << _responseString << std::endl;
}
