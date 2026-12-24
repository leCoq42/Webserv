#include "TargetResolver.hpp"
#include "LocationStruct.hpp"
#include <algorithm>
#include <stdexcept>
#include <system_error>
#include <unordered_map>

namespace fs = std::filesystem;
using Kind = Resolution::Kind;

namespace {

const std::unordered_map<std::string, std::string> interpreters{
	{".cgi", ""},
	{".py", "/usr/bin/python3"},
	{".php", "/usr/lib/cgi-bin/php"},
};

const std::string cgiPrefix = "/cgi-bin";

Resolution	refused(int status) {
	Resolution resolution;
	resolution.kind = Kind::Refused;
	resolution.status = status;
	return resolution;
}

Resolution	found(Kind kind, const fs::path &path) {
	Resolution resolution;
	resolution.kind = kind;
	resolution.path = path;
	return resolution;
}

Resolution	redirect(const std::string &to) {
	Resolution resolution;
	resolution.kind = Kind::Redirect;
	resolution.status = 301;
	resolution.redirectTo = to;
	return resolution;
}

bool	startsWith(std::string_view text, std::string_view prefix) {
	return text.substr(0, prefix.size()) == prefix;
}

bool	endsWith(std::string_view text, std::string_view suffix) {
	return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

std::string	normalized(std::string_view raw) {
	std::string path(raw);
	if (path.empty() || path.front() != '/')
		path.insert(path.begin(), '/');
	while (path.size() > 1 && path.back() == '/')
		path.pop_back();
	return path;
}

bool	nameMatches(std::string_view host, std::string_view name) {
	if (name.empty())
		return false;
	if (name.front() == '*')
		return endsWith(host, name.substr(1));
	if (name.back() == '*')
		return startsWith(host, name.substr(0, name.size() - 1));
	return host == name;
}

// Symlinks are resolved first, so a link pointing out of `dir` is outside it.
bool	isInside(const fs::path &path, const fs::path &dir, std::error_code &ec) {
	fs::path canonicalPath = fs::weakly_canonical(path, ec);
	if (ec)
		return false;
	fs::path canonicalDir = fs::weakly_canonical(dir, ec);
	if (ec)
		return false;
	fs::path relative = canonicalPath.lexically_relative(canonicalDir);
	return !relative.empty() && *relative.begin() != "..";
}

// The single directive value, or nullopt when the directive is absent.
std::optional<std::string>	single(const ConfigContent &directive, const std::string &name) {
	if (directive.content_list.empty())
		return std::nullopt;
	if (directive.content_list.size() > 1)
		throw std::invalid_argument(name + " takes one value");
	return directive.content_list.front();
}

std::vector<std::string>	values(const ConfigContent &directive) {
	return std::vector<std::string>(directive.content_list.begin(), directive.content_list.end());
}

int	parseStatus(const std::string &token) {
	try {
		size_t used = 0;
		int status = std::stoi(token, &used);
		if (used == token.size() && status >= 100 && status <= 599)
			return status;
	}
	catch (const std::exception &) {}
	throw std::invalid_argument("error_page has an invalid status: " + token);
}

} // namespace

TargetResolver::TargetResolver(const std::list<ServerStruct> &servers)
{
	for (const ServerStruct &source : servers) {
		Server server;
		for (const std::string &port : source._port.content_list)
			server.ports.push_back(std::stoi(port));
		server.names = values(source._names);
		server.root = single(source._root, "root").value_or("");
		if (!source._return.content_list.empty())
			server.redirectTo = source._return.content_list.back();
		server.methods = values(source._allowMethods);

		for (const ConfigContent *entry = &source._errorPage; entry; entry = entry->next) {
			if (entry->content_list.empty())
				continue;
			if (entry->content_list.size() < 2)
				throw std::invalid_argument("error_page needs a status and a path");
			std::vector<std::string> tokens = values(*entry);
			for (size_t i = 0; i + 1 < tokens.size(); ++i)
				server.errorPages[parseStatus(tokens[i])] = tokens.back();
		}

		for (const ConfigContent *entry = &source._location; entry; entry = entry->next) {
			if (entry->content_list.empty())
				continue;
			Location location;
			std::vector<std::string> tokens = values(*entry);
			if (tokens.size() == 1 && (tokens[0] == "=" || tokens[0] == "*="))
				throw std::invalid_argument("location " + tokens[0] + " needs a pattern");
			if (tokens.size() == 1)
				location.pattern = normalized(tokens[0]);
			else if (tokens.size() == 2 && tokens[0] == "=") {
				location.match = Location::Match::Exact;
				location.pattern = normalized(tokens[1]);
			}
			else if (tokens.size() == 2 && tokens[0] == "*=") {
				location.match = Location::Match::Suffix;
				location.pattern = tokens[1];
			}
			else
				throw std::invalid_argument("location has an unknown match: " + tokens[0]);

			if (const LocationStruct *block = static_cast<const LocationStruct *>(entry->childs)) {
				if (std::optional<std::string> root = single(block->root, "root"))
					location.root = *root;
				location.index = values(block->index);
				std::optional<std::string> autoindex = single(block->autoindex, "autoindex");
				if (autoindex && *autoindex != "on" && *autoindex != "off")
					throw std::invalid_argument("autoindex must be on or off");
				location.autoindex = autoindex == "on";
				if (!block->_return.content_list.empty())
					location.redirectTo = block->_return.content_list.back();
				location.methods = values(block->allow_methods);
			}
			if (location.match == Location::Match::Prefix && location.pattern == cgiPrefix)
				_cgiRoots.push_back(location.root.value_or(server.root));
			server.locations.push_back(location);
		}
		_servers.push_back(server);
	}
}

const TargetResolver::Server	*TargetResolver::selectServer(int port, std::string_view host) const
{
	host = host.substr(0, host.find(':'));
	const Server	*fallback = nullptr;
	const Server	*best = nullptr;
	size_t			bestLength = 0;

	for (const Server &server : _servers) {
		if (std::find(server.ports.begin(), server.ports.end(), port) == server.ports.end())
			continue;
		if (!fallback)
			fallback = &server;
		for (const std::string &name : server.names) {
			if (nameMatches(host, name) && name.size() > bestLength) {
				best = &server;
				bestLength = name.size();
			}
		}
	}
	return best ? best : fallback;
}

Resolution	TargetResolver::resolve(int port, std::string_view host, std::string_view method,
									std::string_view rawTarget) const
{
	const Server *server = selectServer(port, host);
	if (!server)
		return refused(500);
	if (!server->redirectTo.empty())
		return redirect(server->redirectTo);

	const std::string	target = normalized(rawTarget);
	const Location		*exact = nullptr;
	const Location		*suffix = nullptr;
	const Location		*prefix = nullptr;
	for (const Location &candidate : server->locations) {
		const std::string &pattern = candidate.pattern;
		if (candidate.match == Location::Match::Exact && !exact && target == pattern)
			exact = &candidate;
		else if (candidate.match == Location::Match::Suffix && !suffix && endsWith(target, pattern))
			suffix = &candidate;
		else if (candidate.match == Location::Match::Prefix
			&& (pattern == "/" || target == pattern || startsWith(target, pattern + "/"))
			&& (!prefix || pattern.size() > prefix->pattern.size()))
			prefix = &candidate;
	}
	const Location *location = exact ? exact : suffix ? suffix : prefix;
	if (!location)
		return refused(404);
	if (!location->redirectTo.empty())
		return redirect(location->redirectTo);

	const std::vector<std::string> &methods = location->methods.empty() ? server->methods : location->methods;
	if (std::find(methods.begin(), methods.end(), method) == methods.end())
		return refused(405);

	// A Location's root replaces its prefix (docs/adr/0001-location-root-strips-prefix.md).
	const fs::path	documentRoot = location->root.value_or(server->root);
	std::string		rest;
	if (location->match == Location::Match::Suffix || location->pattern == "/")
		rest = target.substr(1);
	else if (location->match == Location::Match::Prefix && target.size() > location->pattern.size())
		rest = target.substr(location->pattern.size() + 1);
	const fs::path	path = rest.empty() ? documentRoot : documentRoot / rest;

	std::error_code	ec;
	if (!isInside(path, documentRoot, ec))
		return refused(ec ? 500 : 403);

	fs::file_status status = fs::status(path, ec);
	if (status.type() == fs::file_type::not_found)
		return refused(404);
	if (ec)
		return refused(500);
	if (method == "DELETE")
		return fs::is_regular_file(status) ? found(Kind::File, path) : refused(403);

	fs::path file = path;
	if (fs::is_directory(status)) {
		file.clear();
		for (const std::string &name : location->index) {
			fs::path candidate = path / name;
			if (fs::is_regular_file(candidate, ec) && isInside(candidate, documentRoot, ec)) {
				file = candidate;
				break;
			}
		}
		if (file.empty())
			return location->autoindex ? found(Kind::Directory, path) : refused(404);
	}
	else if (!fs::is_regular_file(status))
		return refused(403);

	auto interpreter = interpreters.find(file.extension().string());
	if (interpreter == interpreters.end())
		return found(Kind::File, file);
	if (location->match != Location::Match::Prefix || location->pattern != cgiPrefix)
		return refused(403);
	Resolution script = found(Kind::CgiScript, file);
	script.interpreter = interpreter->second;
	return script;
}

Resolution	TargetResolver::uploadDestination(const Resolution &directory, std::string_view filename) const
{
	if (directory.kind != Kind::Directory)
		return refused(403);
	const fs::path name = fs::path(std::string(filename)).filename();
	if (name.empty() || name == "." || name == "..")
		return refused(400);

	std::error_code ec;
	for (const fs::path &cgiRoot : _cgiRoots) {
		if (isInside(directory.path, cgiRoot, ec) || ec)
			return refused(ec ? 500 : 403);
	}
	const fs::path destination = directory.path / name;
	// writing through an existing link would land wherever it points
	if (fs::is_symlink(fs::symlink_status(destination, ec)))
		return refused(403);
	return found(Kind::File, destination);
}

std::optional<fs::path>	TargetResolver::errorPage(int port, std::string_view host, int status) const
{
	const Server *server = selectServer(port, host);
	if (!server)
		return std::nullopt;
	auto page = server->errorPages.find(status);
	std::error_code ec;
	if (page == server->errorPages.end() || !fs::is_regular_file(page->second, ec))
		return std::nullopt;
	return page->second;
}
