#pragma once

#include "ServerStruct.hpp"
#include <filesystem>
#include <list>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The answer for one request: what its Request target refers to, or the status that refuses it.
struct Resolution {
	enum class Kind { File, Directory, CgiScript, Redirect, Refused };

	Kind					kind = Kind::Refused;
	int						status = 0;		// 301 for Redirect; 400/403/404/405/500 for Refused; 0 otherwise
	std::filesystem::path	path;			// File, Directory, CgiScript
	std::string				interpreter;	// CgiScript only; empty means execute the script directly
	std::string				redirectTo;		// Redirect only
};

// Target resolution: picks the Server and Location for a request and maps its Request target to a
// Resolution inside that Location's Document root. Built once from the parsed config; every lookup
// is const, touches only the filesystem, and never throws.
class TargetResolver {
public:
	// Throws std::invalid_argument when the config contains an entry it cannot interpret.
	explicit TargetResolver(const std::list<ServerStruct> &servers);

	Resolution	resolve(int port, std::string_view host, std::string_view method,
						std::string_view target) const;

	// For a Directory Resolution: where an uploaded file named `filename` may be written.
	// Returns File(path), or Refused with 400 (unusable name) or 403 (not allowed there).
	Resolution	uploadDestination(const Resolution &directory, std::string_view filename) const;

	// The configured error page for `status` on the Server chosen by port and Host, if the file exists.
	std::optional<std::filesystem::path>	errorPage(int port, std::string_view host, int status) const;

private:
	struct Location {
		enum class Match { Prefix, Exact, Suffix };

		Match									match = Match::Prefix;
		std::string								pattern;
		std::optional<std::filesystem::path>	root;
		std::vector<std::string>				index;
		bool									autoindex = false;
		std::string								redirectTo;
		std::vector<std::string>				methods;
	};

	struct Server {
		std::vector<int>						ports;
		std::vector<std::string>				names;
		std::filesystem::path					root;
		std::string								redirectTo;
		std::vector<std::string>				methods;
		std::map<int, std::filesystem::path>	errorPages;
		std::vector<Location>					locations;
	};

	std::vector<Server>					_servers;
	std::vector<std::filesystem::path>	_cgiRoots;

	const Server	*selectServer(int port, std::string_view host) const;
};
