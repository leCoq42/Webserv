#include "doctest.h"
#include "Parser.hpp"
#include "TargetResolver.hpp"
#include <fstream>
#include <stdexcept>
#include <unistd.h>

namespace fs = std::filesystem;
using Kind = Resolution::Kind;

namespace {

class Sandbox {
public:
	Sandbox() {
		static int counter = 0;
		_root = fs::temp_directory_path() / ("webserv-resolver-" + std::to_string(getpid()) + "-" + std::to_string(counter++));
		fs::remove_all(_root);
		fs::create_directories(_root);
	}
	~Sandbox() {
		std::error_code ec;
		fs::remove_all(_root, ec);
	}
	Sandbox(const Sandbox &) = delete;
	Sandbox &operator=(const Sandbox &) = delete;

	fs::path path(const std::string &relative) const { return _root / relative; }
	std::string root() const { return _root.string(); }

	void file(const std::string &relative) const {
		fs::create_directories(path(relative).parent_path());
		std::ofstream(path(relative)) << "content";
	}
	void dir(const std::string &relative) const { fs::create_directories(path(relative)); }
	void link(const std::string &relative, const fs::path &target) const {
		fs::create_directories(path(relative).parent_path());
		fs::create_symlink(target, path(relative));
	}

private:
	fs::path _root;
};

// Runs `config` through the real parser, with every "{root}" replaced by the sandbox directory.
TargetResolver resolverFor(std::string config, const Sandbox &box) {
	for (size_t at = config.find("{root}"); at != std::string::npos; at = config.find("{root}", at))
		config.replace(at, 6, box.root());
	Parser parser;
	std::vector<char> buffer(config.begin(), config.end());
	buffer.push_back('\0');
	REQUIRE(parser.parse_content_to_struct(buffer.data(), config.size()));
	std::list<ServerStruct> servers;
	REQUIRE(load_in_servers(&parser.PS, servers));
	return TargetResolver(servers);
}

} // namespace

TEST_SUITE("Server selection") {
	const std::string config = R"(
server A {
	listen 8080;
	server_name a.test *.test;
	allow_methods GET;
	root {root}/a;
	location / {
		autoindex on;
	}
}
server B {
	listen 8080;
	server_name bee.test *.wild.test www.prefix.*;
	allow_methods GET;
	root {root}/b;
	location / {
		autoindex on;
	}
}
)";

	TEST_CASE("the longest matching server_name picks the Server") {
		Sandbox box;
		box.file("a/page.html");
		box.file("b/page.html");
		TargetResolver resolver = resolverFor(config, box);

		CHECK(resolver.resolve(8080, "bee.test", "GET", "/page.html").path == box.path("b/page.html"));
		CHECK(resolver.resolve(8080, "www.wild.test", "GET", "/page.html").path == box.path("b/page.html"));
		CHECK(resolver.resolve(8080, "other.test", "GET", "/page.html").path == box.path("a/page.html"));
	}

	TEST_CASE("a trailing wildcard matches by prefix") {
		Sandbox box;
		box.file("b/page.html");
		TargetResolver resolver = resolverFor(config, box);

		CHECK(resolver.resolve(8080, "www.prefix.org", "GET", "/page.html").path == box.path("b/page.html"));
	}

	TEST_CASE("the port in the Host header is ignored") {
		Sandbox box;
		box.file("b/page.html");
		TargetResolver resolver = resolverFor(config, box);

		CHECK(resolver.resolve(8080, "bee.test:8080", "GET", "/page.html").path == box.path("b/page.html"));
	}

	TEST_CASE("without a matching name the first Server on the port is used") {
		Sandbox box;
		box.file("a/page.html");
		TargetResolver resolver = resolverFor(config, box);

		CHECK(resolver.resolve(8080, "unknown.org", "GET", "/page.html").path == box.path("a/page.html"));
		CHECK(resolver.resolve(8080, "", "GET", "/page.html").path == box.path("a/page.html"));
	}

	TEST_CASE("a port without a Server is refused instead of crashing") {
		Sandbox box;
		TargetResolver resolver = resolverFor(config, box);

		Resolution resolution = resolver.resolve(9090, "a.test", "GET", "/");
		CHECK(resolution.kind == Kind::Refused);
		CHECK(resolution.status == 500);
	}
}

TEST_SUITE("Location matching") {
	const std::string config = R"(
server M {
	listen 8080;
	allow_methods GET DELETE;
	root {root}/html;
	location / {
		autoindex on;
	}
	location /uploads {
		root {root}/uploads;
		allow_methods GET;
	}
	location /uploads/deep {
		root {root}/deep;
		allow_methods GET;
	}
	location = /exact {
		root {root}/exact;
		index index.html;
	}
	location *= .md {
		root {root}/markdown;
	}
}
)";

	TEST_CASE("the longest prefix wins") {
		Sandbox box;
		box.file("uploads/a.html");
		box.file("deep/a.html");
		TargetResolver resolver = resolverFor(config, box);

		CHECK(resolver.resolve(8080, "", "GET", "/uploads/a.html").path == box.path("uploads/a.html"));
		CHECK(resolver.resolve(8080, "", "GET", "/uploads/deep/a.html").path == box.path("deep/a.html"));
	}

	TEST_CASE("a prefix only matches whole path segments") {
		Sandbox box;
		box.file("html/uploadsX/a.html");
		TargetResolver resolver = resolverFor(config, box);

		CHECK(resolver.resolve(8080, "", "GET", "/uploadsX/a.html").path == box.path("html/uploadsX/a.html"));
	}

	TEST_CASE("an exact Location beats every prefix") {
		Sandbox box;
		box.file("exact/index.html");
		TargetResolver resolver = resolverFor(config, box);

		Resolution resolution = resolver.resolve(8080, "", "GET", "/exact");
		CHECK(resolution.kind == Kind::File);
		CHECK(resolution.path == box.path("exact/index.html"));
	}

	TEST_CASE("a suffix Location beats a prefix and maps the whole target") {
		Sandbox box;
		box.file("markdown/uploads/notes.md");
		TargetResolver resolver = resolverFor(config, box);

		CHECK(resolver.resolve(8080, "", "GET", "/uploads/notes.md").path == box.path("markdown/uploads/notes.md"));
	}

	TEST_CASE("the method never changes which Location matches") {
		Sandbox box;
		box.file("uploads/a.html");
		TargetResolver resolver = resolverFor(config, box);

		Resolution resolution = resolver.resolve(8080, "", "DELETE", "/uploads/a.html");
		CHECK(resolution.kind == Kind::Refused);
		CHECK(resolution.status == 405);
	}

	TEST_CASE("a Location without allow_methods inherits the Server's") {
		Sandbox box;
		box.file("html/a.html");
		TargetResolver resolver = resolverFor(config, box);

		CHECK(resolver.resolve(8080, "", "DELETE", "/a.html").kind == Kind::File);
	}

	TEST_CASE("the leading slash of the target is optional") {
		Sandbox box;
		box.file("uploads/a.html");
		TargetResolver resolver = resolverFor(config, box);

		CHECK(resolver.resolve(8080, "", "GET", "uploads/a.html").path == box.path("uploads/a.html"));
	}

	TEST_CASE("a target no Location matches is not found") {
		Sandbox box;
		TargetResolver resolver = resolverFor(R"(
server N {
	listen 8080;
	allow_methods GET;
	root {root}/html;
	location /only {
		autoindex on;
	}
}
)", box);

		Resolution resolution = resolver.resolve(8080, "", "GET", "/other");
		CHECK(resolution.kind == Kind::Refused);
		CHECK(resolution.status == 404);
	}
}

TEST_SUITE("Redirects") {
	const std::string config = R"(
server R {
	listen 8080;
	allow_methods GET;
	root {root}/html;
	location / {
		autoindex on;
	}
	location /old {
		return 301 http://example.test/new;
	}
}
server S {
	listen 8081;
	allow_methods GET;
	root {root}/html;
	return http://example.test/everything;
	location /old {
		return http://example.test/new;
	}
}
)";

	TEST_CASE("a Location return redirects") {
		Sandbox box;
		TargetResolver resolver = resolverFor(config, box);

		Resolution resolution = resolver.resolve(8080, "", "GET", "/old/page.html");
		CHECK(resolution.kind == Kind::Redirect);
		CHECK(resolution.status == 301);
		CHECK(resolution.redirectTo == "http://example.test/new");
	}

	TEST_CASE("a Server return wins over a Location return") {
		Sandbox box;
		TargetResolver resolver = resolverFor(config, box);

		CHECK(resolver.resolve(8081, "", "GET", "/old").redirectTo == "http://example.test/everything");
	}
}

TEST_SUITE("Mapping, classification and containment") {
	const std::string config = R"(
server C {
	listen 8080;
	allow_methods GET POST DELETE;
	root {root}/html;
	location / {
		index index.html;
		autoindex on;
	}
	location /hoi {
		autoindex on;
	}
	location /closed {
		root {root}/closed;
	}
}
)";

	TEST_CASE("a Location without its own root strips its prefix under the Server root") {
		Sandbox box;
		box.file("html/page.html");
		TargetResolver resolver = resolverFor(config, box);

		CHECK(resolver.resolve(8080, "", "GET", "/hoi/page.html").path == box.path("html/page.html"));
	}

	TEST_CASE("a missing target is not found") {
		Sandbox box;
		box.dir("html");
		TargetResolver resolver = resolverFor(config, box);

		CHECK(resolver.resolve(8080, "", "GET", "/missing.html").status == 404);
	}

	TEST_CASE("a file without an extension is a file") {
		Sandbox box;
		box.file("html/README");
		TargetResolver resolver = resolverFor(config, box);

		Resolution resolution = resolver.resolve(8080, "", "GET", "/README");
		CHECK(resolution.kind == Kind::File);
		CHECK(resolution.path == box.path("html/README"));
	}

	TEST_CASE("a directory with a dot in its name is a directory") {
		Sandbox box;
		box.dir("html/v1.2");
		TargetResolver resolver = resolverFor(config, box);

		Resolution resolution = resolver.resolve(8080, "", "GET", "/v1.2");
		CHECK(resolution.kind == Kind::Directory);
		CHECK(resolution.path == box.path("html/v1.2"));
	}

	TEST_CASE("a directory serves its index file, else a listing when autoindex is on") {
		Sandbox box;
		box.file("html/withindex/index.html");
		box.dir("html/plain");
		TargetResolver resolver = resolverFor(config, box);

		Resolution indexed = resolver.resolve(8080, "", "GET", "/withindex");
		CHECK(indexed.kind == Kind::File);
		CHECK(indexed.path == box.path("html/withindex/index.html"));
		Resolution listed = resolver.resolve(8080, "", "GET", "/plain");
		CHECK(listed.kind == Kind::Directory);
		CHECK(listed.path == box.path("html/plain"));
	}

	TEST_CASE("a directory without index file or autoindex is not found") {
		Sandbox box;
		box.dir("closed");
		TargetResolver resolver = resolverFor(config, box);

		CHECK(resolver.resolve(8080, "", "GET", "/closed").status == 404);
	}

	TEST_CASE("DELETE resolves regular files only") {
		Sandbox box;
		box.file("html/a.txt");
		box.dir("html/folder");
		TargetResolver resolver = resolverFor(config, box);

		CHECK(resolver.resolve(8080, "", "DELETE", "/a.txt").kind == Kind::File);
		Resolution folder = resolver.resolve(8080, "", "DELETE", "/folder");
		CHECK(folder.kind == Kind::Refused);
		CHECK(folder.status == 403);
	}

	TEST_CASE("a symlink that leaves the Document root is refused") {
		Sandbox box;
		box.file("secret/x.html");
		box.dir("html");
		box.link("html/escape", box.path("secret"));
		TargetResolver resolver = resolverFor(config, box);

		Resolution resolution = resolver.resolve(8080, "", "GET", "/escape/x.html");
		CHECK(resolution.kind == Kind::Refused);
		CHECK(resolution.status == 403);
	}

	TEST_CASE("a symlink that stays inside the Document root is followed") {
		Sandbox box;
		box.file("html/real/x.html");
		box.link("html/alias", box.path("html/real"));
		TargetResolver resolver = resolverFor(config, box);

		CHECK(resolver.resolve(8080, "", "GET", "/alias/x.html").kind == Kind::File);
	}

	TEST_CASE("dot-dot segments cannot leave the Document root") {
		Sandbox box;
		box.file("secret/x.html");
		box.dir("html");
		TargetResolver resolver = resolverFor(config, box);

		CHECK(resolver.resolve(8080, "", "GET", "/../secret/x.html").status == 403);
	}
}

TEST_SUITE("CGI scripts and uploads") {
	const std::string config = R"(
server G {
	listen 8080;
	allow_methods GET POST;
	root {root}/html;
	location / {
		autoindex on;
	}
	location /cgi-bin {
		root {root}/scripts;
		autoindex on;
	}
	location /files {
		root {root}/files;
		autoindex on;
	}
	location /alias {
		root {root};
		autoindex on;
	}
}
)";

	TEST_CASE("a script under the /cgi-bin Location's own root is a CGI script") {
		Sandbox box;
		box.file("scripts/run.py");
		box.file("scripts/run.cgi");
		TargetResolver resolver = resolverFor(config, box);

		Resolution python = resolver.resolve(8080, "", "GET", "/cgi-bin/run.py");
		CHECK(python.kind == Kind::CgiScript);
		CHECK(python.path == box.path("scripts/run.py"));
		CHECK(python.interpreter == "/usr/bin/python3");
		Resolution binary = resolver.resolve(8080, "", "POST", "/cgi-bin/run.cgi");
		CHECK(binary.kind == Kind::CgiScript);
		CHECK(binary.interpreter.empty());
	}

	TEST_CASE("a script outside the /cgi-bin Location is refused, not served") {
		Sandbox box;
		box.file("html/run.py");
		box.file("scripts/run.py");
		TargetResolver resolver = resolverFor(config, box);

		CHECK(resolver.resolve(8080, "", "GET", "/run.py").status == 403);
		CHECK(resolver.resolve(8080, "", "GET", "/alias/scripts/run.py").status == 403);
	}

	TEST_CASE("an upload keeps only the file name") {
		Sandbox box;
		box.dir("files");
		TargetResolver resolver = resolverFor(config, box);

		Resolution destination = resolver.uploadDestination(resolver.resolve(8080, "", "POST", "/files"), "../../evil.txt");
		CHECK(destination.kind == Kind::File);
		CHECK(destination.path == box.path("files/evil.txt"));
	}

	TEST_CASE("an upload without a usable file name is a bad request") {
		Sandbox box;
		box.dir("files");
		TargetResolver resolver = resolverFor(config, box);
		Resolution directory = resolver.resolve(8080, "", "POST", "/files");

		CHECK(resolver.uploadDestination(directory, "").status == 400);
		CHECK(resolver.uploadDestination(directory, "..").status == 400);
		CHECK(resolver.uploadDestination(directory, "dir/").status == 400);
	}

	TEST_CASE("an upload onto an existing symlink is refused") {
		Sandbox box;
		box.file("outside.txt");
		box.link("files/link.txt", box.path("outside.txt"));
		TargetResolver resolver = resolverFor(config, box);

		Resolution destination = resolver.uploadDestination(resolver.resolve(8080, "", "POST", "/files"), "link.txt");
		CHECK(destination.kind == Kind::Refused);
		CHECK(destination.status == 403);
	}

	TEST_CASE("an upload into a CGI directory is refused, whichever Location reaches it") {
		Sandbox box;
		box.dir("scripts");
		TargetResolver resolver = resolverFor(config, box);

		CHECK(resolver.uploadDestination(resolver.resolve(8080, "", "POST", "/cgi-bin"), "x.py").status == 403);
		CHECK(resolver.uploadDestination(resolver.resolve(8080, "", "POST", "/alias/scripts"), "x.py").status == 403);
	}

	TEST_CASE("only a Directory resolution accepts uploads") {
		Sandbox box;
		box.file("files/a.txt");
		TargetResolver resolver = resolverFor(config, box);

		CHECK(resolver.uploadDestination(resolver.resolve(8080, "", "POST", "/files/a.txt"), "b.txt").status == 403);
	}
}

TEST_SUITE("Error pages and config errors") {
	TEST_CASE("an error page is found when configured and present") {
		Sandbox box;
		box.file("errors/404.html");
		box.file("errors/50x.html");
		TargetResolver resolver = resolverFor(R"(
server E {
	listen 8080;
	allow_methods GET;
	root {root}/html;
	error_page 404 {root}/errors/404.html;
	error_page 500 502 {root}/errors/50x.html;
	error_page 403 {root}/errors/missing.html;
	location / {
		autoindex on;
	}
}
)", box);

		CHECK(resolver.errorPage(8080, "", 404) == box.path("errors/404.html"));
		CHECK(resolver.errorPage(8080, "", 502) == box.path("errors/50x.html"));
		CHECK_FALSE(resolver.errorPage(8080, "", 403).has_value());
		CHECK_FALSE(resolver.errorPage(8080, "", 418).has_value());
		CHECK_FALSE(resolver.errorPage(9090, "", 404).has_value());
	}

	TEST_CASE("malformed entries fail when the resolver is built") {
		Sandbox box;
		CHECK_THROWS_AS(resolverFor(R"(
server X {
	listen 8080;
	allow_methods GET;
	root {root}/html;
	error_page 404;
	location / {
		autoindex on;
	}
}
)", box), std::invalid_argument);
		CHECK_THROWS_AS(resolverFor(R"(
server X {
	listen 8080;
	allow_methods GET;
	root {root}/html;
	location / {
		autoindex maybe;
	}
}
)", box), std::invalid_argument);
		for (const std::string modifier : {"=", "*="}) {
			CAPTURE(modifier);
			std::string config = R"(
server X {
	listen 8080;
	allow_methods GET;
	root {root}/html;
	location / {
		autoindex on;
	}
	location MODIFIER {
		autoindex on;
	}
}
)";
			config.replace(config.find("MODIFIER"), 8, modifier);
			CHECK_THROWS_AS(resolverFor(config, box), std::invalid_argument);
		}
	}
}
