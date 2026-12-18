#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "apollo.h"

#include <dbglogger.h>
#define LOG dbglogger_log


uint64_t x_to_u64(const char *hex)
{
	uint64_t result, t;
	uint32_t len;
	int c;

	result = 0;
	t = 0;
	len = strlen(hex);

	while (len--) {
		c = *hex++;
		if (c >= '0' && c <= '9')
			t = c - '0';
		else if (c >= 'a' && c <= 'f')
			t = c - 'a' + 10;
		else if (c >= 'A' && c <= 'F')
			t = c - 'A' + 10;
		else
			t = 0;
		result |= t << (len * 4);
	}

	return result;
}

uint8_t * x_to_u8_buffer(const char *hex)
{
	char tmp[3] = { 0, 0, 0 };
	uint8_t *result;
	uint8_t *ptr;
	uint32_t len;

	len = strlen(hex);
	if (!len || (len % 2 != 0))
		return NULL;

	len /= 2;
	result = (uint8_t *)malloc(len);
	if (!result)
		return NULL;

	memset(result, 0, len);
	ptr = result;

	while (len--) {
		tmp[0] = *hex++;
		tmp[1] = *hex++;
		*ptr++ = (uint8_t)x_to_u64(tmp);
	}

	return result;
}

int read_buffer(const char *file_path, uint8_t **buf, size_t *size) {
	FILE *fp;
	uint8_t *file_buf;
	long file_len;
	size_t file_size;

	if ((fp = fopen(file_path, "rb")) == NULL)
		return -1;

	/* a non-seekable file reports -1, which used to become malloc((size_t)-1) */
	if (fseek(fp, 0, SEEK_END) != 0 || (file_len = ftell(fp)) < 0)
	{
		fclose(fp);
		return -1;
	}

	fseek(fp, 0, SEEK_SET);
	file_size = (size_t) file_len;
	file_buf = (uint8_t *)malloc(file_size ? file_size : 1);
	if (!file_buf)
	{
		fclose(fp);
		return -1;
	}

	/* a short read would otherwise leave the tail uninitialized */
	if (fread(file_buf, 1, file_size, fp) != file_size)
	{
		free(file_buf);
		fclose(fp);
		return -1;
	}

	fclose(fp);

	if (buf)
		*buf = file_buf;
	else
		free(file_buf);
	if (size)
		*size = file_size;

	return 0;
}

int write_buffer(const char *file_path, const uint8_t *buf, size_t size)
{
	FILE *fp;
	int ret = 0;

	if ((fp = fopen(file_path, "wb")) == NULL)
		return -1;

	if (fwrite(buf, 1, size, fp) != size)
		ret = -1;

	// buffered data may only reach the device here (e.g. a network file):
	// a failed close means the file is incomplete
	if (fclose(fp) != 0)
		ret = -1;

	return ret;
}

static void clean_eol(char * str)
{
	for (int x = 0, len = strlen(str); x < len; x++)
		if (strncmp(&str[x], "\r\n", 2) == 0)
			str[x] = ' ';
		else if (str[x] == '\r')
			str[x] = '\n';
}

static void remove_char(char * str, int len, char seek)
{
	for (int x = 0; x < len; x++)
		if (str[x] == seek)
			str[x] = '\n';
}

/*
 * Function:		str_ends_with()
 * File:			saves.c
 * Project:			Apollo PS3
 * Description:		Checks to see if a ends with b
 * Arguments:
 *	a:				String
 *	b:				Potential end
 * Return:			pointer if true, NULL if false
 */
static char* str_ends_with(const char * a, const char * b)
{
	int al = strlen(a), bl = strlen(b);
    
	if (al < bl)
		return NULL;

	a += (al - bl);
	while (*a)
		if (toupper(*a++) != toupper(*b++)) return NULL;

	return (char*) (a - bl);
}

/*
 * Function:		str_rtrim()
 * File:			saves.c
 * Project:			Apollo PS3
 * Description:		Trims trailing blanks (' ' and '\t') from a string
 * Arguments:
 *	buffer:			String
 * Return:			Amount of characters removed
 */
/*
 * Tabs count as blanks here, and that reaches further than this line.
 *
 * Every line goes through this before the loader matches it, and the NULs it
 * leaves behind are turned back into newlines (remove_char) before the code
 * bodies are read -- so whatever this trims is trimmed for BOTH passes. While
 * it only knew about spaces, a hand-written patch with a tab after a title
 * ("[Name]\t") had no code at all: the title matched no pattern, so the line
 * fell into the previous code's body. A tab after a code line was as bad in a
 * quieter way -- "XXXXXXXX YYYYYYYY\t" is 18 characters, so the code stopped
 * looking like Save Wizard and was read as a BSD script instead.
 */
static int str_rtrim(char * buffer)
{
	int i, max = strlen(buffer) - 1;
	/* i >= 0 first: a line of nothing but blanks used to walk off the front
	   and read buffer[-1] before the bound was tested. */
	for (i = max; (i >= 0) && (buffer[i] == ' ' || buffer[i] == '\t'); i--)
		buffer[i] = 0;

	return (max - i);
}

/**
 * Returns a zero-padded string (must be freed by the caller).
 * Example: zero_pad_string("ABCD", 8) -> "0000ABCD"
 */
static char *zero_pad_string(const char *str, int total_width)
{
	int str_len = strlen(str);
	int pad_len = (total_width > str_len) ? (total_width - str_len) : 0;

	char *result = malloc(total_width + 1); // +1 for null terminator
	if (!result) return NULL;

	// Fill leading zeros, copy the original string
	memset(result, '0', pad_len);
	strncpy(result + pad_len, str, total_width - pad_len);
	result[total_width] = 0;

	return result;
}

static option_entry_t * parseOptionFromLine(char *line, const char *tag)
{
	option_value_t *optval = NULL;
	option_entry_t *options = (option_entry_t *)malloc(sizeof(option_entry_t));
	int x = 0, len = strlen(line);

	if (!options)
		return NULL;

	options->id = apollo_hash_djb2((uint8_t*)tag, strlen(tag));
	options->line = strdup(tag);
	options->opts = list_alloc();

	if (!options->line || !options->opts)
	{
		free(options->line);
		list_free(options->opts);
		free(options);
		return NULL;
	}

	LOG("Loading Option '%s' %08X", tag, options->id);

	while (x < len)
	{
		if (x >= len)
			break;
		int oldX = x;
		
		while (x < len && line[x] != '=' && line[x] != ';')
			x++;
		
		if (line[x] == '=')
		{
			line[x] = 0;

			/* "A=B=C;" — the pending value never gets a name, don't leak it */
			if (optval)
			{
				free(optval->value);
				free(optval);
			}

			optval = (option_value_t *)malloc(sizeof(option_value_t));
			if (!optval)
				break;

			optval->name = NULL;
			optval->value = zero_pad_string(&line[oldX], strlen(tag));

			if (!optval->value)
			{
				free(optval);
				optval = NULL;
			}
		}
		else if (optval)
		{
			line[x] = 0;
			optval->name = strdup(&line[oldX]);

			if (!optval->name || !list_append(options->opts, optval))
			{
				free(optval->name);
				free(optval->value);
				free(optval);
				optval = NULL;
				break;
			}

			LOG("%s %s='%s'", tag, optval->value, optval->name);
			optval = NULL;
		}

		x++;
	}

	/* trailing "=value" with no closing ';' */
	if (optval)
	{
		free(optval->value);
		free(optval);
	}

	return options;
}

static void get_code_options(code_entry_t* entry, list_t* opt_list)
{
	list_node_t* node;
	option_entry_t* opt;
	option_value_t* val;
	int i = 0;

	if (entry->options_count == 1 && entry->options != NULL)
		return;

	opt = calloc(entry->options_count, sizeof(option_entry_t));
	if (!opt)
	{
		LOG("Error: unable to allocate %d options", entry->options_count);
		return;
	}

	if (entry->options)
	{
		i++;
		memcpy(opt, entry->options, sizeof(option_entry_t));
		free(entry->options);
	}
	entry->options = opt;

	/* `options_count` only counts the tags that resolve to a known option, so
	 * `i` must be bounded: an unknown `{tag}` in the body would write past the
	 * array otherwise */
	for (char *end, *tag = strchr(entry->codes, '{'); tag && i < entry->options_count; tag = strchr(tag, '{'))
	{
		if ((end = strchr(tag, '}')) == NULL)
			break;

		entry->options[i].sel = -1;
		entry->options[i].id = apollo_hash_djb2((uint8_t*) tag, (end - tag) + 1);
		tag++;

		// search tag and deep copy the option values
		for (node = list_head(opt_list); (opt = list_get(node)); node = list_next(node))
		{
			if (opt->id == entry->options[i].id)
			{
				LOG("Load Option ID: %08X", entry->options[i].id);

				entry->options[i].line = strdup(opt->line);
				entry->options[i].opts = list_alloc();

				for (node = list_head(opt->opts); (val = list_get(node)); node = list_next(node))
				{
					option_value_t* newval = (option_value_t*)malloc(sizeof(option_value_t));
					if (!newval)
						break;

					newval->name = strdup(val->name);
					newval->value = strdup(val->value);

					if (!newval->name || !newval->value || !list_append(entry->options[i].opts, newval))
					{
						free(newval->name);
						free(newval->value);
						free(newval);
						break;
					}
				}
				break;
			}
		}
		i++;
	}
}

static int count_mod_tags(const char* line, const char* tag)
{
	int k;

	for (k = 0; (line = strstr(line, tag)) != NULL; k++)
		line++;

	return k;
}

// Expects buffer without CR's (\r)
static void get_patch_code(char* buffer, int code_id, code_entry_t* entry, list_t* opts)
{
	int i=0;
	char *tmp = NULL;
	char *res = calloc(1, 1);
	char *line = strtok(buffer, "\n");
	/* Type inferred from the body's shape, kept apart from entry->type so that
	   a type the patch DECLARED ([SW:...], [BSD:...], [PYTHON:...]) is never
	   overwritten by it. Zero until a code line is seen; once BSD it stays
	   BSD, since one line the Save Wizard format cannot express rules the
	   whole code out. */
	uint8_t inferred = 0;

	if (!res)
	{
		LOG("Error: out of memory");
		entry->codes = NULL;
		return;
	}

	while (line)
	{
		if ((wildcard_match(line, "[*]") ||
			wildcard_match(line, "; --- * ---") ||
			wildcard_match_icase(line, "GROUP:*")) && (i++ == code_id))
		{
			LOG("Reading patch code for '%s'...", line);

			for (line = strtok(NULL, "\n"); line != NULL; line = strtok(NULL, "\n"))
			{
				if ((wildcard_match(line, "; --- * ---")) 	||
					(wildcard_match(line, ":*"))			||
					(wildcard_match(line, "[*]"))			||
					(wildcard_match(line, "{*}*{/*}"))		||
					(wildcard_match_icase(line, "PATH:*"))	||
					(wildcard_match_icase(line, "GROUP:*")))
				{
						break;
				}

				if (!wildcard_match(line, ";*"))
				{
					tmp = NULL;
					if (asprintf(&tmp, "%s%s\n", res, line) < 0 || !tmp)
					{
						LOG("Error: out of memory");
						break;
					}

					free(res);
					res = tmp;

//			    	LOG("%s", line);
					if (!entry->type && inferred != APOLLO_CODE_BSD)
						inferred = wildcard_match(line, "\?\?\?\?\?\?\?\? \?\?\?\?\?\?\?\?")
						         ? APOLLO_CODE_SAVEWIZARD : APOLLO_CODE_BSD;

					if (wildcard_match(line, "*{*}*"))
					{
						list_node_t* node;
						option_entry_t* opt;

						for (node = list_head(opts); (opt = list_get(node)); node = list_next(node))
							entry->options_count += count_mod_tags(line, opt->line);
					}
				}
			}
		}
		if (i > code_id || !line)
			break;

		line = strtok(NULL, "\n");
	}

//	LOG("Result (%s)", res);
	entry->codes = res;

	/* Declared wins; otherwise take what the body looked like. */
	if (!entry->type)
		entry->type = inferred;
}

int apollo_load_code_list(char* buffer, list_t* list_codes, apollo_get_files_cb_t get_files_opt, const char* save_path)
{
	int code_count = 0;
	code_entry_t * code;
	char * file_opt = NULL;
	char filePath[256] = "";
	char group = 0;
	list_t* opt_list = list_alloc();
	size_t bufferLen = strlen(buffer);
	list_node_t* node = list_tail(list_codes);

	if (!opt_list)
	{
		LOG("Error: out of memory");
		return 0;
	}

	clean_eol(buffer);
	for (char *line = strtok(buffer, "\n"); line != NULL; line = strtok(NULL, "\n"))
	{
		str_rtrim(line);
		if (wildcard_match(line, ":*"))
		{
			char* tmp_mask;

			strncpy(filePath, line+1, sizeof(filePath)-1);
			LOG("FILE: %s\n", filePath);

			if (strrchr(filePath, '\\'))
				tmp_mask = strrchr(filePath, '\\')+1;
			else
				tmp_mask = filePath;

			if (strchr(tmp_mask, '*') && get_files_opt)
				file_opt = tmp_mask;
			else
				file_opt = NULL;

		}
		else if (wildcard_match(line, "{*}*{/*}"))
		{
			// options
			char *tmp = strdup(line);
			char *end = tmp ? strchr(tmp, '}') : NULL;
			option_entry_t* opt = NULL;

			if (!end)
			{
				LOG("Error: unable to parse option '%s'", line);
				free(tmp);
				continue;
			}

			line = tmp+1;
			*end++ = 0;
			line = end;
			end = strchr(line, '{');
			*end++ = 0;
			*end = '{';

			opt = parseOptionFromLine(line, end);
			if (opt)
				list_append(opt_list, opt);

			free(tmp);
		}
		else if (wildcard_match_icase(line, "PATH:*"))
		{
			//
		}
		else if (wildcard_match(line, "[*]") ||
				wildcard_match(line, "; --- * ---") ||
				wildcard_match_icase(line, "GROUP:*"))
		{
			code = calloc(1, sizeof(code_entry_t));
			if (!code)
			{
				LOG("Error: out of memory");
				continue;
			}

			/* type stays 0 = "not decided": get_patch_code() works it out
			   from the body unless one of the headers below states it. */

			/* Group headers first. They are not prefixes -- they name a
			   heading rather than a code, they can arrive unbracketed, and the
			   backslash form rewrites the title in place -- and no title can be
			   both, since a group's first token is always GROUP (or "; ---").
			   Testing them here is what keeps the loop below free to compose. */
			if (wildcard_match_icase(line, "*GROUP:\\*"))
			{
				group = 0;
				line = strrchr(line, '\\');
				line[0] = ' ';
			}
			else if (wildcard_match_icase(line, "[GROUP:*"))
			{
				line += 6;
				group = APOLLO_CODE_FLAG_PARENT;
				LOG("GROUP: %s\n", line+1);
			}
			else if (wildcard_match(line, "; --- * ---") || wildcard_match_icase(line, "GROUP:*"))
			{
				line += 5;
				group = APOLLO_CODE_FLAG_PARENT;
				LOG("GROUP: %s\n", line+1);
			}
			/* Title prefixes. `line` points one character BEFORE the token --
			   at the '[' to start with, then at the ':' each round leaves behind
			   -- so the patterns match at line+1, the offsets are the token
			   lengths, and the single line++ below still lands on the name.
			   Looping is what lets them compose: "[BE:SW:Name]". */
			else while (1)
			{
				if (wildcard_match_icase(line + 1, "DEFAULT:*"))
				{
					line += 8;
					code->activated = 1;
				}
				else if (wildcard_match_icase(line + 1, "INFO:*"))
				{
					line += 5;
					code->flags |= APOLLO_CODE_FLAG_ALERT;
				}
				else if (wildcard_match_icase(line + 1, "PYTHON:*"))
				{
					line += 7;
					code->type = APOLLO_CODE_PYTHON;
				}
				/* Save Wizard and BSD are otherwise told apart by the shape of
				   the body -- Save Wizard only when EVERY line is exactly
				   "XXXXXXXX YYYYYYYY" -- so a code with one line the format
				   cannot express becomes BSD and stops working, with no way for
				   the author to say otherwise. These two headers are that way. */
				else if (wildcard_match_icase(line + 1, "SW:*"))
				{
					line += 3;
					code->type = APOLLO_CODE_SAVEWIZARD;
				}
				else if (wildcard_match_icase(line + 1, "BSD:*"))
				{
					line += 4;
					code->type = APOLLO_CODE_BSD;
				}
				/* Byte order is one choice, not two bits: the last one written
				   wins, rather than leaving both set for apollo_apply_sw_code()
				   to resolve by the order it happens to test them in. */
				else if (wildcard_match_icase(line + 1, "LE:*"))
				{
					line += 3;
					code->flags &= ~APOLLO_CODE_FLAG_ORDER_BE;
					code->flags |= APOLLO_CODE_FLAG_ORDER_LE;
				}
				else if (wildcard_match_icase(line + 1, "BE:*"))
				{
					line += 3;
					code->flags &= ~APOLLO_CODE_FLAG_ORDER_LE;
					code->flags |= APOLLO_CODE_FLAG_ORDER_BE;
				}
				else break;
			}
			line++;

			code->options = (file_opt ? get_files_opt(save_path, file_opt) : NULL);
			code->options_count = (file_opt ? 1 : 0);
			code->file = strdup(filePath);
			code->name = strdup(line);

			if (!code->file || !code->name || !list_append(list_codes, code))
			{
				LOG("Error: out of memory");
				free(code->file);
				free(code->name);
				free(code);
				continue;
			}

			if (wildcard_match_icase(code->name, "*(REQUIRED)*"))
				code->flags |= APOLLO_CODE_FLAG_REQUIRED;

			switch (group)
			{
				case APOLLO_CODE_FLAG_PARENT:
					code->flags |= APOLLO_CODE_FLAG_PARENT;
					group = APOLLO_CODE_FLAG_CHILD;
					break;

				case APOLLO_CODE_FLAG_CHILD:
					code->flags |= APOLLO_CODE_FLAG_CHILD;
					break;
			}

			char* end = strrchr(code->name, ']');
			if (end) *end = 0;

			end = str_ends_with(code->name, " ---");
			if (end) *end = 0;
		}
	}

	/* Second pass: fill in the bodies of what this call appended. That is
	   everything after the mark taken on entry -- or the whole list, when the
	   caller handed us an empty one and there was no tail to mark. Callers
	   normally seed a header node of their own (the game name row), which is
	   why the mark exists at all. */
	node = node ? list_next(node) : list_head(list_codes);

	for (; node != NULL; node = list_next(node))
	{
		code = list_get(node);
		// remove 0x00 from previous strtok(...)
		remove_char(buffer, bufferLen, '\0');
		get_patch_code(buffer, code_count++, code, opt_list);

		/* Nothing declared and nothing to infer from (an empty body, or the
		   parse ran out of memory): keep the historical default rather than
		   hand a caller a code whose type is 0. */
		if (!code->type)
			code->type = APOLLO_CODE_SAVEWIZARD;

#ifdef APOLLO_NO_PYTHON
		/* Built without MicroPython: keep Python codes listed, so the user
		   knows they exist, but disabled, so they can't be applied. */
		if (code->type == APOLLO_CODE_PYTHON)
			code->flags |= APOLLO_CODE_FLAG_DISABLED;
#endif

		if(!code->codes || !code->codes[0])
			code->flags |= APOLLO_CODE_FLAG_EMPTY;
		else if (code->options_count)
			get_code_options(code, opt_list);

		LOG("[%d] Name: %s\nFile: %s\nCode (%d): %s\n", code_count, code->name, code->file, code->type, code->codes);
	}

	// clean up options list
	for (node = list_head(opt_list); node != NULL; node = list_next(node))
	{
		option_value_t* val;
		option_entry_t* opt = list_get(node);
		// clean up value list
		for (list_node_t* node2 = list_head(opt->opts); (val = list_get(node2)); node2 = list_next(node2))
		{
			free(val->name);
			free(val->value);
			free(val);
		}
		list_free(opt->opts);
		free(opt->line);
		free(opt);
	}
	list_free(opt_list);

	return code_count;
}

void apollo_free_code_entry(code_entry_t* code)
{
	if (!code)
		return;

	for (int i = 0; code->options && i < code->options_count; i++)
	{
		option_value_t* val;
		list_node_t* node;

		for (node = list_head(code->options[i].opts); (val = list_get(node)); node = list_next(node))
		{
			free(val->name);
			free(val->value);
			free(val);
		}
		// a {tag} with no matching option block leaves the slot zeroed, and
		// both of these take NULL
		list_free(code->options[i].opts);
		free(code->options[i].line);
	}

	free(code->options);
	free(code->codes);
	free(code->name);
	free(code->file);
	free(code);
}

void apollo_free_code_list(list_t* list_codes, list_node_t* first)
{
	for (list_node_t* node = first; node != NULL; node = list_next(node))
		apollo_free_code_entry(list_get(node));

	list_free(list_codes);
}
