# Webserv

An HTTP/1.1 server configured with nginx-style `server` and `location` blocks. It serves static files, directory listings, uploads, deletes, and CGI scripts.

## Configuration

**Server**:
One `server {}` block in the config file, chosen for a request by its listening port and then by matching the Host header against its `server_name`s.
_Avoid_: virtual host, ServerStruct, server config

**Location**:
One `location {}` block inside a **Server**, matched against the **Request target** by prefix, exact (`=`), or suffix (`*=`) rules.
_Avoid_: route, LocationStruct

**Document root**:
The directory a **Location** maps **Request targets** into: the **Location**'s own `root`, or its **Server**'s `root` when it has none. Every **Resolution** stays inside it.
_Avoid_: current root, base dir

## Requests

**Request target**:
The path from the request line, without the query string.
_Avoid_: URI, URL, request path

**Resolution**:
The answer for one request: what its **Request target** refers to under the chosen **Server** and **Location** (file, directory listing, CGI script, upload directory, or redirect), or the status that refuses it.
_Avoid_: final path, permission, "permissioned" path

**Target resolution**:
Producing a **Resolution** from a **Request target**, method, Host, and port.
_Avoid_: file access, permission check

**CGI script**:
A file that is executed rather than served: its extension has an interpreter and it lies under the **Document root** of the **Server**'s `/cgi-bin` **Location**.
_Avoid_: cgi-bin file, script

**Upload directory**:
A directory **Resolution** that a GET would show as a listing, and that accepts files from a POST request. Never inside the **Document root** of any **Server**'s `/cgi-bin` **Location**, whichever **Location** the POST arrives through.
_Avoid_: upload folder, upload path
