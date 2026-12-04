/*
*   Apollo web server - a small embedded HTTP/1.0 server (GET and HEAD)
*
*   It was moved here from dbglogger (dbg_webserver_*), so every Apollo platform
*   can share it. The request/response structures keep the same layout as
*   dbglogger's dWebRequest_t/dWebResponse_t, so moving an app from dbglogger is
*   a rename:
*
*     dWebRequest_t              -> web_request_t
*     dWebResponse_t             -> web_response_t
*     dWebReqHandler_t           -> web_handler_t
*     dbg_webserver_start()      -> web_server_start()
*     dbg_webserver_stop()       -> web_server_stop()
*     dbg_simpleWebServerHandler -> web_simple_handler
*
*   The names are different on purpose: an app can link both libraries while it
*   moves over, without duplicate symbols or typedefs.
*/

#ifndef _APOLLO_WEB_H_
#define _APOLLO_WEB_H_

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define APOLLO_WEB_METHOD_GET    'G'
#define APOLLO_WEB_METHOD_HEAD   'H'
#define APOLLO_WEB_METHOD_POST   'P'

typedef struct {
	char method;        // APOLLO_WEB_METHOD_GET, APOLLO_WEB_METHOD_HEAD or APOLLO_WEB_METHOD_POST
	char *resource;     // URL-decoded path, without the query string (e.g. "/saves/a b.zip")

	// POST only (NULL / 0 for GET and HEAD)
	char *content_type;      // the Content-Type header, e.g. "multipart/form-data; boundary=..."
	int64_t content_length;  // body size in bytes
	void *body;              // internal: read the body with the web_body_* / web_multipart_* functions
} web_request_t;

/*
	A handler fills the response and returns non-zero to send it, or returns
	0 to send a "404 Not Found" page. The response starts zeroed.

	- File:   data = malloc'd file path to send (its extension sets the Content-Type).
	          A path that can't be opened sends a 404.
	- Memory: data = malloc'd buffer, size = its length in bytes, and
	          type = an extension for the Content-Type (e.g. ".html").

	The server frees data after sending it.
	New fields will only be added at the end of these structures.
*/
typedef struct {
	char type[8];
	char *data;
	int64_t size;
} web_response_t;

typedef int (*web_handler_t)(web_request_t* request, web_response_t* response, void* usr_data);

// Starts the server in background threads. Returns 1 on success, 0 on error
// (no network, port in use, or a server already running).
int web_server_start(int port, web_handler_t handler, void* usr_data);

// Stops the server and waits for its threads to finish. Safe to call if it isn't running.
void web_server_stop(void);

// Returns the port the server is running on, or 0 if it's stopped.
int web_server_running(void);

/*
	Sets the devices web_simple_handler lists at "/", as a NULL-terminated array
	such as { "mc0:", "mc1:", "mass:", NULL }. Devices that can't be opened are
	hidden. When devices are set, URL "/mc0:/APOLLO/" maps to path "mc0:/APOLLO/".
	Absolute mount points such as { "/cd", "/sd", NULL } (all starting with '/')
	keep their paths ("/cd/APOLLO/"), and only paths inside them are served.
	NULL restores the platform default: "mc0:", "mc1:" and "mass:" on PS2, and
	none elsewhere ("/" lists the root folder, or the KOS mount points on
	Dreamcast). The array must stay valid while the server runs.
*/
void web_set_root_devices(const char** devices);

// Returns `str` with & < > " ' escaped for HTML text and attribute values, as a
// malloc'd string (free() it), or NULL if out of memory. NULL `str` gives "".
char* web_html_escape(const char* str);

// Appends printf-style text to a malloc'd buffer (start with *buf = NULL and
// *len = 0), for handlers that build pages. Returns 1, or 0 if out of memory
// (the buffer is left as it was: free it).
int web_printf(char** buf, size_t* len, const char* fmt, ...);

/*
	POST bodies

	A handler may read the body of a POST request while it runs (not after it
	returns). Whatever it leaves unread is dropped. Requests without a
	Content-Length, or with Transfer-Encoding: chunked, are refused (411).
	All reads wait up to 5 seconds for data from the client.
*/

// Reads up to `len` bytes of the body. Returns the number of bytes read, 0 at
// the end of the body, or -1 on error or timeout.
int web_body_read(web_request_t* request, void* buf, size_t len);

// Reads the rest of the body into a malloc'd, NUL-terminated buffer (free() it).
// Returns NULL if it's larger than `max` bytes, or on error.
char* web_body_read_all(web_request_t* request, size_t max);

// Finds `name` in an "application/x-www-form-urlencoded" body ("a=1&b=two+words")
// and copies its decoded value to `out`. Returns 1 if found, 0 if not.
int web_form_value(const char* body, const char* name, char* out, size_t size);

// One part of a "multipart/form-data" body: a form field or an uploaded file
typedef struct {
	char name[64];        // form field name
	char filename[256];   // uploaded file name, without folders ("" for a plain field)
	char type[64];        // the part's Content-Type ("" if none)
} web_part_t;

// Moves to the next part, skipping what's left of the current one, and fills
// `part` with its headers. Returns 1, 0 when there are no more parts, or -1 on
// error (not a multipart body, malformed data, timeout).
int web_multipart_next(web_request_t* request, web_part_t* part);

// Reads up to `len` bytes of the current part's data. Returns the number of
// bytes read, 0 at the end of the part, or -1 on error.
int web_multipart_read(web_request_t* request, void* buf, size_t len);

// Writes the rest of the current part to the file at `path`. Returns 1 on
// success; on error it removes the file and returns 0.
int web_multipart_save(web_request_t* request, const char* path);

// A handler that serves the whole file system: directory listings and files.
int web_simple_handler(web_request_t* request, web_response_t* response, void* usr_data);

#ifdef __cplusplus
}
#endif

#endif /* !_APOLLO_WEB_H_ */
