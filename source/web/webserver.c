/*
*   Apollo web server - a small embedded HTTP/1.0 server (GET, HEAD and POST)
*
*   Based on dbglogger's webserver.c (http://beej.us/guide/bgnet/ simple server).
*   One listener thread accepts connections and hands them to WEB_WORKERS
*   worker threads through a queue (see web_port.h for the platform settings).
*/

#include <stdio.h>
#include <stdarg.h>
#include <ctype.h>
#include <errno.h>
#include <dirent.h>
#include <time.h>

#include "types.h"
#include "apollo_web.h"
#include "web_port.h"
#include "web_html.h"

#define WEB_BACKLOG         8
#define WEB_QUEUE_SIZE      16
#define WEB_REQUEST_MAX     4096
#define WEB_IO_TIMEOUT_MS   5000      // give up on a client that sends nothing
#define WEB_POLL_MS         250       // how often idle threads check for a stop
#define WEB_LINGER_MS       10000     // how long to wait for a client to close after a response
#define WEB_SEND_TIMEOUT_MS 30000     // drop a client that takes no data for this long
#define WEB_SEND_CHUNK      (16*1024)
#define WEB_SERVER_NAME     "Apollo"
#define WEB_BOUNDARY_MAX    70        // RFC 2046 limit for a multipart boundary
#define WEB_MULTIPART_BUF   (8*1024)  // multipart lookahead; also limits a part's header lines

#define N_ELEMS(x)  (sizeof(x) / sizeof((x)[0]))

typedef struct {
	char *buf;
	size_t len;
	size_t cap;
	int err;
} strbuf_t;

typedef struct {
	char *name;
	int dir;
} web_entry_t;

enum { MP_INIT, MP_PART, MP_PART_END, MP_DONE, MP_ERROR };

// A POST request's body, and the multipart reader's state
typedef struct {
	int fd;
	const char *pre;          // body bytes that came in with the headers
	size_t pre_len;
	int64_t left;             // body bytes not read yet
	int expect_continue;      // the client waits for "100 Continue" before sending the body

	int mp_state;
	char delim[4 + WEB_BOUNDARY_MAX + 1];   // "\r\n--" + boundary
	size_t delim_len;
	char *mp_buf;
	size_t mp_pos, mp_len;
} web_body_t;

static struct {
	int sockfd;
	volatile int running;     // port number while running, 0 when stopped
	web_handler_t handler;
	void* usr_data;
	web_thread_t listener;
#if WEB_WORKERS > 0
	web_thread_t workers[WEB_WORKERS];
	int workers_started;
	web_mutex_t lock;
	web_cond_t cond;
	int queue[WEB_QUEUE_SIZE];
	int q_head;
	int q_count;
#endif
} srv = { .sockfd = -1 };

static const char** root_devices = NULL;      // NULL: WEB_DEFAULT_DEVICES

static const struct {
	const char *ext;
	const char *type;
} content_types[] = {
	{ NULL,    "application/octet-stream" },
	{ ".html", "text/html; charset=utf-8" },
	{ ".htm",  "text/html; charset=utf-8" },
	{ ".txt",  "text/plain; charset=utf-8" },
	{ ".xml",  "application/xml" },
	{ ".css",  "text/css" },
	{ ".js",   "application/javascript" },
	{ ".json", "application/json" },
	{ ".png",  "image/png" },
	{ ".gif",  "image/gif" },
	{ ".jpg",  "image/jpeg" },
	{ ".jpeg", "image/jpeg" },
	{ ".bmp",  "image/bmp" },
	{ ".zip",  "application/zip" },
};

// ---------------------------------------------------------------------------
// String buffer
// ---------------------------------------------------------------------------
static void sb_add(strbuf_t* sb, const char* s, size_t n)
{
	if (sb->err)
		return;

	if (sb->len + n + 1 > sb->cap)
	{
		size_t cap = sb->cap ? sb->cap : 1024;
		char* tmp;

		while (cap < sb->len + n + 1)
			cap *= 2;

		if ((tmp = realloc(sb->buf, cap)) == NULL)
		{
			sb->err = 1;
			return;
		}
		sb->buf = tmp;
		sb->cap = cap;
	}

	memcpy(sb->buf + sb->len, s, n);
	sb->len += n;
	sb->buf[sb->len] = 0;
}

static void sb_str(strbuf_t* sb, const char* s)
{
	sb_add(sb, s, strlen(s));
}

static void sb_printf(strbuf_t* sb, const char* fmt, ...)
{
	va_list ap;
	char* tmp;
	int len;

	va_start(ap, fmt);
	len = vasprintf(&tmp, fmt, ap);
	va_end(ap);

	if (len < 0)
	{
		sb->err = 1;
		return;
	}

	sb_add(sb, tmp, len);
	free(tmp);
}

// HTML text and attribute values
static void sb_html(strbuf_t* sb, const char* s)
{
	for (; *s; s++)
	{
		switch (*s)
		{
		case '&': sb_str(sb, "&amp;"); break;
		case '<': sb_str(sb, "&lt;"); break;
		case '>': sb_str(sb, "&gt;"); break;
		case '"': sb_str(sb, "&quot;"); break;
		case '\'': sb_str(sb, "&#39;"); break;
		default: sb_add(sb, s, 1); break;
		}
	}
}

char* web_html_escape(const char* str)
{
	strbuf_t sb = { 0 };

	sb_html(&sb, str ? str : "");
	if (sb.err)
	{
		free(sb.buf);
		return NULL;
	}

	// an empty string leaves no buffer
	return sb.buf ? sb.buf : strdup("");
}

int web_printf(char** buf, size_t* len, const char* fmt, ...)
{
	va_list ap;
	char *out;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);

	if (n < 0 || (out = realloc(*buf, *len + n + 1)) == NULL)
		return 0;

	va_start(ap, fmt);
	vsnprintf(out + *len, n + 1, fmt, ap);
	va_end(ap);

	*buf = out;
	*len += n;

	return 1;
}

// URL paths: keeps '/' and ':' (device names like "mc0:"), percent-encodes the rest
static void sb_url(strbuf_t* sb, const char* s)
{
	char hex[4];

	for (; *s; s++)
	{
		unsigned char c = (unsigned char) *s;

		if (isalnum(c) || strchr("-._~/:", c))
			sb_add(sb, s, 1);
		else
		{
			snprintf(hex, sizeof(hex), "%%%02X", c);
			sb_add(sb, hex, 3);
		}
	}
}

// ---------------------------------------------------------------------------
// HTTP
// ---------------------------------------------------------------------------
static const char* get_content_type(const char *path)
{
	const char *ext = strrchr(path, '.');

	for (size_t i = 1; ext && i < N_ELEMS(content_types); i++)
		if (strcasecmp(ext, content_types[i].ext) == 0)
			return content_types[i].type;

	return content_types[0].type;
}

static void url_decode(char *str)
{
	char *out = str;

	for (; *str; str++, out++)
	{
		if (str[0] == '%' && isxdigit((unsigned char) str[1]) && isxdigit((unsigned char) str[2]))
		{
			char hex[3] = { str[1], str[2], 0 };

			*out = (char) strtol(hex, NULL, 16);
			str += 2;
		}
		else
			*out = *str;
	}
	*out = 0;
}

static int send_all(int fd, const void* data, size_t len)
{
	const char* p = data;
	time_t progress = time(NULL);

	while (len > 0)
	{
		ssize_t ret = send(fd, p, len, WEB_SEND_FLAGS | WEB_SEND_NOWAIT);

		if (ret > 0)
		{
			p += ret;
			len -= ret;
			progress = time(NULL);
			continue;
		}

		if (ret < 0 && errno == EINTR)
			continue;

		// send buffer full: wait for room, but not forever
		if (ret < 0 && web_would_block())
		{
			if (!srv.running || time(NULL) - progress >= WEB_SEND_TIMEOUT_MS / 1000)
			{
				LOG("[web] send timeout");
				return 0;
			}

			web_wait_writable(fd, WEB_POLL_MS);
			continue;
		}

		LOG("[web] send error (%d)", errno);
		return 0;
	}

	return 1;
}

static int send_header(int fd, const char* status, const char* type, int64_t len)
{
	char buf[512];

	snprintf(buf, sizeof(buf), "HTTP/1.0 %s\r\n"
		"Connection: close\r\n"
		"Cache-Control: no-cache\r\n"
		"Content-Type: %s\r\n"
		"Content-Length: %lld\r\n"
		"Server: " WEB_SERVER_NAME "\r\n\r\n", status, type, (long long) len);

	return send_all(fd, buf, strlen(buf));
}

static void send_error(int fd, int code, char method)
{
	const char* status;
	const char* body;

	switch (code)
	{
	case 400: status = "400 Bad Request"; body = "Bad Request\r\n"; break;
	case 411: status = "411 Length Required"; body = "Length Required\r\n"; break;
	case 501: status = "501 Not Implemented"; body = "Not Implemented\r\n"; break;
	case 503: status = "503 Service Unavailable"; body = "Server busy, try again\r\n"; break;
	default:  status = "404 Not Found"; body = ERROR_PAGE; break;
	}

	if (send_header(fd, status, (code == 404) ? "text/html" : "text/plain", strlen(body)) && method != APOLLO_WEB_METHOD_HEAD)
		send_all(fd, body, strlen(body));
}

static int serve_response(int fd, const web_response_t* res, char method)
{
	struct stat st;
	FILE *fp;
	char *buf;
	size_t len;
	long fsize;

	// Response in memory
	if (res->data && res->size > 0)
	{
		if (send_header(fd, "200 OK", get_content_type(res->type), res->size) && method != APOLLO_WEB_METHOD_HEAD)
			send_all(fd, res->data, (size_t) res->size);

		return 200;
	}

	// Response from a file
	if (!res->data || stat(res->data, &st) < 0 || S_ISDIR(st.st_mode) || (fp = fopen(res->data, "rb")) == NULL)
	{
		send_error(fd, 404, method);
		return 404;
	}

	fseek(fp, 0, SEEK_END);
	fsize = ftell(fp);
	fseek(fp, 0, SEEK_SET);

	LOG("[web] sending %s (%ld bytes)", res->data, fsize);
	if (!send_header(fd, "200 OK", get_content_type(res->type[0] ? res->type : res->data), fsize) ||
		method == APOLLO_WEB_METHOD_HEAD || (buf = malloc(WEB_SEND_CHUNK)) == NULL)
	{
		fclose(fp);
		return 200;
	}

	while (srv.running && (len = fread(buf, 1, WEB_SEND_CHUNK, fp)) > 0)
		if (!send_all(fd, buf, len))
			break;

	free(buf);
	fclose(fp);

	return 200;
}

// Waits for data from a client, checking for a server stop
static int wait_client(int fd)
{
	for (int waited = 0; srv.running && waited < WEB_IO_TIMEOUT_MS; waited += WEB_POLL_MS)
	{
		int ret = web_wait_readable(fd, WEB_POLL_MS);

		if (ret != 0)
			return (ret > 0);
	}

	return 0;
}

// Reads the request line and headers (the body, if any, is ignored)
static size_t read_request(int fd, char* buf, size_t max)
{
	size_t len = 0;

	buf[0] = 0;
	while (len < max && wait_client(fd))
	{
		ssize_t ret = recv(fd, buf + len, max - len, 0);

		if (ret < 0 && errno == EINTR)
			continue;

		if (ret <= 0)
			break;

		len += ret;
		buf[len] = 0;

		if (strstr(buf, "\r\n\r\n") || strstr(buf, "\n\n"))
			break;
	}

	return len;
}

// Header `name` (case-insensitive): its value, or NULL
static const char* header_value(char* line, const char* name)
{
	size_t len = strlen(name);

	if (strncasecmp(line, name, len) != 0 || line[len] != ':')
		return NULL;

	for (line += len + 1; *line == ' ' || *line == '\t'; line++)
		;

	return line;
}

// The request line and headers (up to `hdr_end`). Returns 0 if the request is
// valid, or the HTTP error code to send.
static int parse_request(char *buf, const char* hdr_end, web_request_t* req, web_body_t* body)
{
	char *path, *end, *line, *next;
	const char *val;
	int has_length = 0;

	if ((end = strpbrk(buf, "\r\n")) == NULL)
		return 400;
	next = end + 1 + (end[0] == '\r' && end[1] == '\n');
	*end = 0;

	if (strncmp(buf, "GET ", 4) == 0)
	{
		req->method = APOLLO_WEB_METHOD_GET;
		path = buf + 4;
	}
	else if (strncmp(buf, "HEAD ", 5) == 0)
	{
		req->method = APOLLO_WEB_METHOD_HEAD;
		path = buf + 5;
	}
	else if (strncmp(buf, "POST ", 5) == 0)
	{
		req->method = APOLLO_WEB_METHOD_POST;
		path = buf + 5;
	}
	else
		return 501;

	while (*path == ' ')
		path++;

	if ((end = strchr(path, ' ')) != NULL)
		*end = 0;

	// absolute form: "GET http://host:port/path HTTP/1.0"
	if (strncasecmp(path, "http://", 7) == 0)
	{
		path = strchr(path + 7, '/');
		if (!path)
			path = "/";
	}

	if (*path != '/')
		return 400;

	if (req->method != APOLLO_WEB_METHOD_POST)
		goto done;

	// a POST body needs the complete headers
	if (!hdr_end)
		return 400;

	for (line = next; line < hdr_end; line = next)
	{
		if ((end = memchr(line, '\n', hdr_end - line)) == NULL)
			break;

		next = end + 1;
		if (end > line && end[-1] == '\r')
			end--;
		*end = 0;

		if ((val = header_value(line, "Content-Length")) != NULL)
		{
			char *num_end;
			long long len = strtoll(val, &num_end, 10);

			while (*num_end == ' ' || *num_end == '\t')
				num_end++;

			if (num_end == val || *num_end || len < 0)
				return 400;

			req->content_length = len;
			has_length = 1;
		}
		else if ((val = header_value(line, "Content-Type")) != NULL)
		{
			free(req->content_type);
			req->content_type = strdup(val);
		}
		else if ((val = header_value(line, "Transfer-Encoding")) != NULL)
		{
			if (strcasecmp(val, "identity") != 0)
				return 411;
		}
		else if ((val = header_value(line, "Expect")) != NULL)
			body->expect_continue = (strcasecmp(val, "100-continue") == 0);
	}

	if (!has_length)
		return 411;

	body->left = req->content_length;
	req->body = body;

done:
	if ((req->resource = strdup(path)) == NULL)
		return 400;

	req->resource[strcspn(req->resource, "?#")] = 0;
	url_decode(req->resource);

	return 0;
}

// End of the headers (the start of the body), or NULL if they're incomplete
static const char* find_header_end(const char* buf)
{
	const char* crlf = strstr(buf, "\r\n\r\n");
	const char* lf = strstr(buf, "\n\n");

	if (crlf && (!lf || crlf < lf))
		return crlf + 4;

	return lf ? lf + 2 : NULL;
}

/*
	Lingering close: after the response, wait for the client to close its side
	(reading and dropping anything else it sends) before closing ours. With
	"Connection: close" the client only closes once it has the whole response,
	so nothing is left in our send buffer. Closing earlier can cut the end of
	the response: KOS then finishes the send in the background, and that path
	lost data (and crashed) in testing; other TCP stacks may send a reset if
	unread request data is left.
*/
static void close_client(int fd)
{
	char tmp[256];

	for (int waited = 0; srv.running && waited < WEB_LINGER_MS; )
	{
		int ret = web_wait_readable(fd, WEB_POLL_MS);

		if (ret < 0)
			break;

		if (ret == 0)
		{
			waited += WEB_POLL_MS;
			continue;
		}

		ret = recv(fd, tmp, sizeof(tmp), 0);
		if (ret < 0 && errno == EINTR)
			continue;

		// 0: the client closed its side
		if (ret <= 0)
			break;
	}

	web_close(fd);
}

static const char* method_name(char method)
{
	switch (method)
	{
	case APOLLO_WEB_METHOD_HEAD: return "HEAD";
	case APOLLO_WEB_METHOD_POST: return "POST";
	default: return "GET";
	}
}

static void client_process(int fd)
{
	web_request_t req;
	web_response_t res;
	web_body_t body;
	const char *hdr_end;
	size_t len;
	int code;
	char *buf = malloc(WEB_REQUEST_MAX + 1);

	if (!buf)
	{
		web_close(fd);
		return;
	}

	if ((len = read_request(fd, buf, WEB_REQUEST_MAX)) == 0)
		goto end;

	memset(&req, 0, sizeof(req));
	memset(&body, 0, sizeof(body));
	hdr_end = find_header_end(buf);

	if ((code = parse_request(buf, hdr_end, &req, &body)) != 0)
	{
		LOG("[web] bad request (%d)", code);
		send_error(fd, code, APOLLO_WEB_METHOD_GET);
		free(req.resource);
		free(req.content_type);
		goto end;
	}

	if (req.body)
	{
		// body bytes that arrived with the headers
		body.fd = fd;
		body.pre = hdr_end;
		body.pre_len = len - (hdr_end - buf);
		if ((int64_t) body.pre_len > body.left)
			body.pre_len = (size_t) body.left;

		LOG("[web] POST %s (%lld bytes)", req.resource, (long long) req.content_length);
	}
	else
		LOG("[web] %s %s", method_name(req.method), req.resource);

	memset(&res, 0, sizeof(res));
	if (srv.handler && srv.handler(&req, &res, srv.usr_data))
		serve_response(fd, &res, req.method);
	else
		send_error(fd, 404, req.method);

	free(res.data);
	free(req.resource);
	free(req.content_type);
	free(body.mp_buf);

end:
	free(buf);
	close_client(fd);
}

// ---------------------------------------------------------------------------
// POST bodies
// ---------------------------------------------------------------------------
int web_body_read(web_request_t* req, void* out, size_t len)
{
	web_body_t* b = req ? req->body : NULL;
	ssize_t ret;

	if (!b)
		return -1;

	if (b->left <= 0 || !len)
		return 0;

	if ((int64_t) len > b->left)
		len = (size_t) b->left;

	if (b->pre_len)
	{
		if (len > b->pre_len)
			len = b->pre_len;

		memcpy(out, b->pre, len);
		b->pre += len;
		b->pre_len -= len;
		b->left -= len;
		return (int) len;
	}

	// the client sends the body once we ask for it
	if (b->expect_continue)
	{
		b->expect_continue = 0;
		send_all(b->fd, "HTTP/1.1 100 Continue\r\n\r\n", 25);
	}

	if (len > INT32_MAX)
		len = INT32_MAX;

	while (wait_client(b->fd))
	{
		ret = recv(b->fd, out, len, 0);

		if (ret < 0 && errno == EINTR)
			continue;

		if (ret <= 0)
			break;

		b->left -= ret;
		return (int) ret;
	}

	LOG("[web] body read error (%lld bytes left)", (long long) b->left);
	return -1;
}

char* web_body_read_all(web_request_t* req, size_t max)
{
	web_body_t* b = req ? req->body : NULL;
	size_t size, got = 0;
	char *out;
	int ret;

	if (!b || b->left > (int64_t) max)
		return NULL;

	size = (size_t) b->left;
	if ((out = malloc(size + 1)) == NULL)
		return NULL;

	while (got < size)
	{
		if ((ret = web_body_read(req, out + got, size - got)) <= 0)
		{
			free(out);
			return NULL;
		}
		got += ret;
	}

	out[got] = 0;
	return out;
}

// Decodes `len` bytes of a form value ('+' is a space, %XX a byte) into out
static void form_decode(const char* src, size_t len, char* out, size_t size)
{
	size_t n = 0;

	for (size_t i = 0; i < len && n + 1 < size; i++)
	{
		if (src[i] == '+')
			out[n++] = ' ';
		else if (src[i] == '%' && i + 2 < len && isxdigit((unsigned char) src[i+1]) && isxdigit((unsigned char) src[i+2]))
		{
			char hex[3] = { src[i+1], src[i+2], 0 };

			out[n++] = (char) strtol(hex, NULL, 16);
			i += 2;
		}
		else
			out[n++] = src[i];
	}

	if (size)
		out[n] = 0;
}

int web_form_value(const char* body, const char* name, char* out, size_t size)
{
	char key[128];

	for (const char* p = body; p && *p; )
	{
		const char* end = p + strcspn(p, "&");
		const char* eq = memchr(p, '=', end - p);

		form_decode(p, (eq ? eq : end) - p, key, sizeof(key));
		if (strcmp(key, name) == 0)
		{
			if (eq)
				form_decode(eq + 1, end - eq - 1, out, size);
			else if (size)
				out[0] = 0;

			return 1;
		}

		p = *end ? end + 1 : end;
	}

	return 0;
}

// Reads more of the body into the multipart buffer. Returns the bytes added,
// 0 if the buffer is full or the body has ended, or -1 on error.
static int mp_fill(web_request_t* req)
{
	web_body_t* b = req->body;
	int ret;

	if (b->mp_pos)
	{
		memmove(b->mp_buf, b->mp_buf + b->mp_pos, b->mp_len - b->mp_pos);
		b->mp_len -= b->mp_pos;
		b->mp_pos = 0;
	}

	if (b->mp_len == WEB_MULTIPART_BUF)
		return 0;

	ret = web_body_read(req, b->mp_buf + b->mp_len, WEB_MULTIPART_BUF - b->mp_len);
	if (ret > 0)
		b->mp_len += ret;

	return ret;
}

static long mp_find(const char* buf, size_t len, const char* what, size_t what_len)
{
	for (size_t i = 0; i + what_len <= len; i++)
		if (buf[i] == what[0] && memcmp(buf + i, what, what_len) == 0)
			return (long) i;

	return -1;
}

// `param` of a header value such as: form-data; name="file"; filename="a.bin"
static void header_param(const char* value, const char* param, char* out, size_t size)
{
	size_t plen = strlen(param);

	out[0] = 0;
	for (const char* p = strchr(value, ';'); p; p = strchr(p, ';'))
	{
		const char *v, *end;

		for (p++; *p == ' ' || *p == '\t'; p++)
			;

		if (strncasecmp(p, param, plen) != 0 || p[plen] != '=')
			continue;

		v = p + plen + 1;
		if (*v == '"')
			end = strchr(++v, '"');
		else
			end = v + strcspn(v, "; \t");

		if (!end)
			end = v + strlen(v);

		snprintf(out, size, "%.*s", (int)(end - v), v);
		return;
	}
}

// Reads the boundary from the Content-Type and sets up the reader
static int mp_init(web_request_t* req)
{
	web_body_t* b = req->body;
	char boundary[WEB_BOUNDARY_MAX + 2];

	b->mp_state = MP_ERROR;
	if (!req->content_type || strncasecmp(req->content_type, "multipart/form-data", 19) != 0)
		return 0;

	header_param(req->content_type, "boundary", boundary, sizeof(boundary));
	if (!boundary[0] || strlen(boundary) > WEB_BOUNDARY_MAX || (b->mp_buf = malloc(WEB_MULTIPART_BUF)) == NULL)
		return 0;

	b->delim_len = snprintf(b->delim, sizeof(b->delim), "\r\n--%s", boundary);

	// the first boundary has no CRLF before it: add one, so every boundary looks the same
	memcpy(b->mp_buf, "\r\n", 2);
	b->mp_len = 2;
	b->mp_pos = 0;

	// what comes before the first boundary is read (and skipped) like a part
	b->mp_state = MP_PART;
	return 1;
}

int web_multipart_read(web_request_t* req, void* out, size_t len)
{
	web_body_t* b = req ? req->body : NULL;
	size_t avail, safe;
	long idx;

	if (!b || b->mp_state != MP_PART)
		return (b && (b->mp_state == MP_PART_END || b->mp_state == MP_DONE)) ? 0 : -1;

	if (len > INT32_MAX)
		len = INT32_MAX;

	while (1)
	{
		avail = b->mp_len - b->mp_pos;
		idx = mp_find(b->mp_buf + b->mp_pos, avail, b->delim, b->delim_len);

		if (idx == 0)
		{
			b->mp_pos += b->delim_len;
			b->mp_state = MP_PART_END;
			return 0;
		}

		// data up to the boundary, or up to where a boundary could still start
		safe = (idx > 0) ? (size_t) idx : (avail >= b->delim_len ? avail - (b->delim_len - 1) : 0);
		if (safe > 0)
		{
			if (len > safe)
				len = safe;

			memcpy(out, b->mp_buf + b->mp_pos, len);
			b->mp_pos += len;
			return (int) len;
		}

		if (mp_fill(req) <= 0)
		{
			LOG("[web] multipart: body ended without a closing boundary");
			b->mp_state = MP_ERROR;
			return -1;
		}
	}
}

int web_multipart_next(web_request_t* req, web_part_t* part)
{
	web_body_t* b = req ? req->body : NULL;
	char tmp[512], line[512];
	const char* val;
	long eol;
	int ret;

	if (!b || !part)
		return -1;

	if (b->mp_state == MP_INIT && !mp_init(req))
		return -1;

	// skip the rest of the current part
	while (b->mp_state == MP_PART)
		if ((ret = web_multipart_read(req, tmp, sizeof(tmp))) < 0)
			return -1;

	if (b->mp_state == MP_DONE)
		return 0;

	if (b->mp_state != MP_PART_END)
		return -1;

	memset(part, 0, sizeof(web_part_t));
	b->mp_state = MP_ERROR;

	// after a boundary: "--" ends the body, a line break starts the next part's headers
	while (1)
	{
		if ((eol = mp_find(b->mp_buf + b->mp_pos, b->mp_len - b->mp_pos, "\r\n", 2)) >= 0)
			break;

		if (b->mp_len - b->mp_pos >= 2 && memcmp(b->mp_buf + b->mp_pos, "--", 2) == 0)
		{
			b->mp_state = MP_DONE;
			return 0;
		}

		if (mp_fill(req) <= 0)
			return -1;
	}

	if (eol >= 2 && memcmp(b->mp_buf + b->mp_pos, "--", 2) == 0)
	{
		b->mp_state = MP_DONE;
		return 0;
	}
	b->mp_pos += eol + 2;

	// the part's headers, up to an empty line
	while (1)
	{
		if ((eol = mp_find(b->mp_buf + b->mp_pos, b->mp_len - b->mp_pos, "\r\n", 2)) < 0)
		{
			if (mp_fill(req) <= 0)
			{
				LOG("[web] multipart: bad part headers");
				return -1;
			}
			continue;
		}

		if (eol == 0)
		{
			b->mp_pos += 2;
			break;
		}

		snprintf(line, sizeof(line), "%.*s", (int) eol, b->mp_buf + b->mp_pos);
		b->mp_pos += eol + 2;

		if ((val = header_value(line, "Content-Disposition")) != NULL)
		{
			char *name;

			header_param(val, "name", part->name, sizeof(part->name));
			header_param(val, "filename", part->filename, sizeof(part->filename));

			// only the file name: some browsers send a whole path
			if ((name = strrchr(part->filename, '/')) != NULL || (name = strrchr(part->filename, '\\')) != NULL)
				memmove(part->filename, name + 1, strlen(name + 1) + 1);
		}
		else if ((val = header_value(line, "Content-Type")) != NULL)
			snprintf(part->type, sizeof(part->type), "%s", val);
	}

	b->mp_state = MP_PART;
	return 1;
}

int web_multipart_save(web_request_t* req, const char* path)
{
	FILE* fp;
	char* buf;
	int ret = -1;

	if (!path || (buf = malloc(WEB_SEND_CHUNK)) == NULL)
		return 0;

	if ((fp = fopen(path, "wb")) == NULL)
	{
		LOG("[web] can't create %s", path);
		free(buf);
		return 0;
	}

	while ((ret = web_multipart_read(req, buf, WEB_SEND_CHUNK)) > 0)
		if (fwrite(buf, 1, ret, fp) != (size_t) ret)
		{
			ret = -1;
			break;
		}

	free(buf);
	if (fclose(fp) != 0)
		ret = -1;

	if (ret < 0)
	{
		LOG("[web] upload to %s failed", path);
		remove(path);
		return 0;
	}

	return 1;
}

// ---------------------------------------------------------------------------
// Threads
// ---------------------------------------------------------------------------
#if WEB_WORKERS > 0
static int queue_push(int fd)
{
	int ok = 0;

	web_mutex_lock(&srv.lock);
	if (srv.q_count < WEB_QUEUE_SIZE)
	{
		srv.queue[(srv.q_head + srv.q_count) % WEB_QUEUE_SIZE] = fd;
		srv.q_count++;
		ok = 1;
		web_cond_signal(&srv.cond);
	}
	web_mutex_unlock(&srv.lock);

	return ok;
}

static void* worker_thread(void* arg)
{
	int fd;

	while (1)
	{
		web_mutex_lock(&srv.lock);
		while (srv.running && srv.q_count == 0)
			web_cond_wait(&srv.cond, &srv.lock);

		if (!srv.running)
		{
			web_mutex_unlock(&srv.lock);
			break;
		}

		fd = srv.queue[srv.q_head];
		srv.q_head = (srv.q_head + 1) % WEB_QUEUE_SIZE;
		srv.q_count--;
		web_mutex_unlock(&srv.lock);

		client_process(fd);
	}

	return NULL;
}

static void workers_stop(void)
{
	web_mutex_lock(&srv.lock);
	web_cond_broadcast(&srv.cond);
	web_mutex_unlock(&srv.lock);

	for (int i = 0; i < srv.workers_started; i++)
		web_thread_join(srv.workers[i]);

	// connections that were accepted but never served
	for (; srv.q_count > 0; srv.q_count--)
	{
		web_close(srv.queue[srv.q_head]);
		srv.q_head = (srv.q_head + 1) % WEB_QUEUE_SIZE;
	}

	srv.workers_started = 0;
	web_cond_destroy(&srv.cond);
	web_mutex_destroy(&srv.lock);
}
#endif

static void* listener_thread(void* arg)
{
	struct sockaddr_in addr;
	socklen_t addr_len;
	int fd, ret;

	LOG("[web] listening on port %d", srv.running);
	while (srv.running)
	{
		ret = web_wait_readable(srv.sockfd, WEB_POLL_MS);
		if (ret < 0)
			usleep(WEB_POLL_MS * 1000);

		if (ret <= 0 || !srv.running)
			continue;

		addr_len = sizeof(addr);
		if ((fd = accept(srv.sockfd, (struct sockaddr*) &addr, &addr_len)) < 0)
		{
			LOG("[web] accept error (%d)", errno);
			continue;
		}

		// inet_ntoa (not inet_ntop): ps2sdk only has this one. Only this thread calls it.
		LOG("[web] connection from %s", inet_ntoa(addr.sin_addr));

		if (WEB_CLIENT_SNDBUF)
		{
			uint32_t sndbuf = WEB_CLIENT_SNDBUF;

			setsockopt(fd, SOL_SOCKET, SO_SNDBUF, (const void*) &sndbuf, sizeof(sndbuf));
		}

#if WEB_WORKERS > 0
		if (!queue_push(fd))
		{
			send_error(fd, 503, APOLLO_WEB_METHOD_GET);
			web_close(fd);
		}
#else
		client_process(fd);
#endif
	}

	LOG("[web] listener stopped");
	return NULL;
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
int web_server_start(int port, web_handler_t handler, void* usr_data)
{
	int yes = 1, ok;
	struct sockaddr_in sa;

	if (srv.running || port <= 0 || port > 0xFFFF)
		return 0;

	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons(port);
	sa.sin_addr.s_addr = htonl(WEB_BIND_ADDR);

	if ((srv.sockfd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) < 0)
	{
		LOG("[web] socket error (%d)", errno);
		return 0;
	}

	if (setsockopt(srv.sockfd, SOL_SOCKET, SO_REUSEADDR, (const void*) &yes, sizeof(yes)) < 0)
		LOG("[web] setsockopt(SO_REUSEADDR) error (%d)", errno);

	if (bind(srv.sockfd, (struct sockaddr *) &sa, sizeof(sa)) < 0 || listen(srv.sockfd, WEB_BACKLOG) < 0)
	{
		LOG("[web] bind/listen error on port %d (%d)", port, errno);
		web_close(srv.sockfd);
		srv.sockfd = -1;
		return 0;
	}

	srv.handler = handler;
	srv.usr_data = usr_data;
	srv.running = port;

#if WEB_WORKERS > 0
	web_mutex_init(&srv.lock);
	web_cond_init(&srv.cond);
	srv.q_head = srv.q_count = 0;

	for (srv.workers_started = 0; srv.workers_started < WEB_WORKERS; srv.workers_started++)
		if (!web_thread_create(&srv.workers[srv.workers_started], worker_thread, NULL))
			break;

	ok = (srv.workers_started > 0) && web_thread_create(&srv.listener, listener_thread, NULL);
#else
	ok = web_thread_create(&srv.listener, listener_thread, NULL);
#endif

	if (!ok)
	{
		srv.running = 0;
#if WEB_WORKERS > 0
		workers_stop();
#endif
		LOG("[web] thread error");
		web_close(srv.sockfd);
		srv.sockfd = -1;
		return 0;
	}

	LOG("[web] server started on port %d", port);
	return 1;
}

void web_server_stop(void)
{
	if (!srv.running)
		return;

	srv.running = 0;
	web_thread_join(srv.listener);
#if WEB_WORKERS > 0
	workers_stop();
#endif

	web_close(srv.sockfd);
	srv.sockfd = -1;

	LOG("[web] server stopped");
}

int web_server_running(void)
{
	return srv.running;
}

void web_set_root_devices(const char** devices)
{
	root_devices = devices;
}

// ---------------------------------------------------------------------------
// Simple file system handler
// ---------------------------------------------------------------------------
static int entry_cmp(const void* a, const void* b)
{
	const web_entry_t* ea = a;
	const web_entry_t* eb = b;

	if (ea->dir != eb->dir)
		return eb->dir - ea->dir;

	return strcasecmp(ea->name, eb->name);
}

static int entry_is_dir(const char* dir_path, const struct dirent* d)
{
	struct stat st;
	char *path;
	int ret;

#if defined(DT_DIR) && defined(DT_UNKNOWN) && !defined(__PS2__)
	// ps2sdk doesn't fill in d_type
	if (d->d_type != DT_UNKNOWN)
		return (d->d_type == DT_DIR);
#endif

	if (asprintf(&path, "%s%s%s", dir_path, (dir_path[strlen(dir_path)-1] == '/') ? "" : "/", d->d_name) < 0)
		return 0;

	ret = (stat(path, &st) == 0 && S_ISDIR(st.st_mode));
	free(path);

	return ret;
}

static void list_header(strbuf_t* sb, const char* resource)
{
	strbuf_t title = {0}, href = {0}, link = {0};

	sb_html(&title, resource);
	sb_url(&href, resource);
	sb_html(&link, href.buf ? href.buf : "");

	if (title.err || href.err || link.err)
		sb->err = 1;
	else
		sb_printf(sb, LIST_HEADER, title.buf, link.buf, title.buf);

	free(title.buf);
	free(href.buf);
	free(link.buf);
}

static void list_item(strbuf_t* sb, const char* base, const char* name, int dir)
{
	const char *ext = strrchr(name, '.');

	sb_str(sb, "<li><a href=\"");
	sb_url(sb, base);
	sb_url(sb, name);
	sb_str(sb, dir ? "/" : "");
	sb_str(sb, "\" title=\"");
	sb_html(sb, name);
	sb_str(sb, dir ? "\" class=\"folder\">" : "\" class=\"file ");
	if (!dir)
	{
		sb_html(sb, ext ? ext + 1 : "");
		sb_str(sb, "\">");
	}
	sb_html(sb, name);
	sb_str(sb, "</a></li>");
}

static int list_finish(strbuf_t* sb, web_response_t* res)
{
	sb_str(sb, LIST_END);
	if (sb->err)
	{
		free(sb->buf);
		return 0;
	}

	snprintf(res->type, sizeof(res->type), ".html");
	res->data = sb->buf;
	res->size = sb->len;

	return 1;
}

// "/" with root devices: one folder per device that can be opened
static int list_devices(const char** devices, web_response_t* res)
{
	strbuf_t sb = {0};
	char *path;
	DIR *dir;

	list_header(&sb, "/");
	for (int i = 0; devices[i]; i++)
	{
		if (asprintf(&path, "%s/", devices[i]) < 0)
			continue;

		dir = opendir(path);
		free(path);
		if (!dir)
			continue;

		closedir(dir);
		// an absolute mount point ("/cd") is linked as "/cd/", a device ("mc0:") as "/mc0:/"
		list_item(&sb, "/", devices[i] + (devices[i][0] == '/'), 1);
	}

	return list_finish(&sb, res);
}

// a ".." path segment ("/../") could leave the mount points
static int has_parent_ref(const char* path)
{
	for (const char* p = path; (p = strstr(p, "..")) != NULL; p += 2)
		if ((p == path || p[-1] == '/') && (p[2] == 0 || p[2] == '/'))
			return 1;

	return 0;
}

// "/cd/APOLLO/" is inside mount point "/cd"; "/cdrom/" isn't
static int under_mount_point(const char** devices, const char* path)
{
	for (int i = 0; devices[i]; i++)
	{
		size_t len = strlen(devices[i]);

		if (strncmp(path, devices[i], len) == 0 && (path[len] == 0 || path[len] == '/'))
			return 1;
	}

	return 0;
}

int web_simple_handler(web_request_t* req, web_response_t* res, void* usr_data)
{
	const char** devices = NULL;
	strbuf_t sb = {0};
	web_entry_t *entries = NULL, *tmp;
	size_t count = 0, max = 0;
	struct dirent *d;
	char *path, *base, *slash;
	DIR *dir;

	memset(res, 0, sizeof(web_response_t));
	devices = root_devices ? root_devices : WEB_DEFAULT_DEVICES;

	if (devices)
	{
		if (strcmp(req->resource, "/") == 0)
			return list_devices(devices, res);

		if (devices[0][0] == '/')
		{
			// absolute mount points ("/cd", "/sd"): only paths inside one of them
			if (!under_mount_point(devices, req->resource) || has_parent_ref(req->resource) || (path = strdup(req->resource)) == NULL)
				return 0;
		}
		// "/mc0:/APOLLO/" is "mc0:/APOLLO/", and a device root keeps its slash: "/mc0:" is "mc0:/"
		else if (asprintf(&path, "%s%s", req->resource + 1, strchr(req->resource + 1, '/') ? "" : "/") < 0)
			return 0;
	}
	else if ((path = strdup(req->resource)) == NULL)
		return 0;

	// not a folder: send it as a file
	if ((dir = opendir(path)) == NULL)
	{
		res->data = path;
		return 1;
	}

	LOG("[web] listing %s", path);
	while ((d = readdir(dir)) != NULL)
	{
		if (strcmp(d->d_name, ".") == 0 || strcmp(d->d_name, "..") == 0)
			continue;

		if (count == max)
		{
			max = max ? max * 2 : 64;
			if ((tmp = realloc(entries, max * sizeof(web_entry_t))) == NULL)
				break;
			entries = tmp;
		}

		if ((entries[count].name = strdup(d->d_name)) == NULL)
			break;

		entries[count].dir = entry_is_dir(path, d);
		count++;
	}
	closedir(dir);
	free(path);

	if (count)
		qsort(entries, count, sizeof(web_entry_t), entry_cmp);

	// links are absolute, so they work with or without a trailing slash in the URL
	if (asprintf(&base, "%s%s", req->resource, (req->resource[strlen(req->resource)-1] == '/') ? "" : "/") < 0)
		base = NULL;

	list_header(&sb, req->resource);
	if (base && strcmp(base, "/") != 0)
	{
		// parent folder: "/a/b/" -> "/a/"
		char *parent = strdup(base);

		if (parent)
		{
			parent[strlen(parent)-1] = 0;
			slash = strrchr(parent, '/');
			slash[1] = 0;

			sb_str(&sb, "<li><a href=\"");
			sb_url(&sb, parent);
			sb_str(&sb, "\" title=\"..\" class=\"folder\">..</a></li>");
			free(parent);
		}
	}

	for (size_t i = 0; i < count; i++)
	{
		if (base)
			list_item(&sb, base, entries[i].name, entries[i].dir);

		free(entries[i].name);
	}
	free(entries);

	if (!base)
	{
		free(sb.buf);
		return 0;
	}
	free(base);

	return list_finish(&sb, res);
}
