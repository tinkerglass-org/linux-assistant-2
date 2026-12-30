/* SPDX-License-Identifier: GPL-3.0-only */
#include <winsock2.h>
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "firmware.h"

/*
 * The app asks DJI's server for the list of versions, for the description of a version and for its
 * files, all with QNetworkAccessManager::get(). When dji-assistant.sh has put the product into
 * FIRMWARE, these requests go there. The app checks DJI's signature and the MD5 sums as always.
 */
#define FIRMWARE "C:/dji-firmware"
#define NAME_CHARACTERS "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-"

/* ---- redirects ---- */

/*
 * For a firmware file DJI's server sends a redirect to the real place, and the app insists on one. So
 * these requests go to a server in here that redirects http://127.0.0.1:PORT/x to FIRMWARE/x.
 */
static int server_port;

static DWORD WINAPI send_redirects(void *arg)
{
	SOCKET s, listener = (SOCKET)(uintptr_t)arg;
	char text[8192], path[200];
	DWORD timeout = 3000;

	while ((s = accept(listener, NULL, NULL)) != INVALID_SOCKET) {
		int n = 0, k;
		setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char *)&timeout, sizeof timeout);
		do {
			k = recv(s, text + n, (int)sizeof text - 1 - n, 0);
			n += k > 0 ? k : 0;
			text[n] = 0;
		} while (k > 0 && !strstr(text, "\r\n\r\n"));
		if (k > 0 && sscanf(text, "GET %199[" NAME_CHARACTERS "/] ", path) == 1) {
			n = snprintf(text, sizeof text,
				     "HTTP/1.1 302 Found\r\nLocation: file:///" FIRMWARE "%s\r\n"
				     "Content-Length: 0\r\nConnection: close\r\n\r\n",
				     path);
			send(s, text, n, 0);
			shutdown(s, SD_SEND);
			recv(s, text, sizeof text, 0); /* until the app closes it */
		}
		closesocket(s);
	}
	return 0;
}

static int start_server(void)
{
	WSADATA w;
	struct sockaddr_in addr = {.sin_family = AF_INET};
	int len = sizeof addr;
	HANDLE thread;
	SOCKET s;

	if (WSAStartup(MAKEWORD(2, 2), &w))
		return 0;
	s = socket(AF_INET, SOCK_STREAM, 0);
	if (s == INVALID_SOCKET)
		return 0;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (bind(s, (struct sockaddr *)&addr, sizeof addr) || listen(s, 16) ||
	    getsockname(s, (struct sockaddr *)&addr, &len) ||
	    !(thread = CreateThread(NULL, 0, send_redirects, (void *)(uintptr_t)s, 0, NULL))) {
		closesocket(s);
		return 0;
	}
	CloseHandle(thread);
	server_port = ntohs(addr.sin_port);
	return 1;
}

/* ---- the app's requests ---- */

typedef struct { void *d; } qt_object; /* QUrl, QByteArray and QNetworkRequest are one pointer each */
#define THISCALL __attribute__((thiscall))

static struct {
	void *(THISCALL *get)(void *manager, const qt_object *request); /* the original */
	void (THISCALL *request_copy)(qt_object *request, const qt_object *from);
	void (THISCALL *request_free)(qt_object *request);
	qt_object *(THISCALL *request_url)(const qt_object *request, qt_object *url);
	void (THISCALL *request_set_url)(qt_object *request, const qt_object *url);
	qt_object *(THISCALL *url_encoded)(const qt_object *url, qt_object *bytes, int options);
	qt_object *(__cdecl *url_from)(qt_object *url, const qt_object *bytes, int mode);
	void (THISCALL *url_free)(qt_object *url);
	void (THISCALL *bytes_new)(qt_object *bytes, const char *data, int size);
	const char *(THISCALL *bytes_data)(const qt_object *bytes);
	void (THISCALL *bytes_free)(qt_object *bytes);
} qt;

/* The value of a query parameter, if it can be a file name. */
static int query_value(const char *url, const char *name, char *out, size_t size)
{
	size_t n = strlen(name), len;
	const char *p = strchr(url, '?');

	while (p && !(!strncmp(p + 1, name, n) && p[n + 1] == '='))
		p = strchr(p + 1, '&');
	if (!p)
		return 0;
	p += n + 2;
	len = strcspn(p, "&#");
	if (!len || len >= size || *p == '.' || strspn(p, NAME_CHARACTERS) < len)
		return 0;
	memcpy(out, p, len);
	out[len] = 0;
	return 1;
}

/* The new address for a request to DJI's server, 0: it stays as it is. */
static int local_address(const char *url, char *local, size_t size)
{
	static const char server[] = "https://mydjiflight.dji.com/getfile/";
	char product[32], version[32], name[128], path[MAX_PATH];
	int redirect = 0;

	if (strncmp(url, server, sizeof server - 1) || !query_value(url, "product_id", product, sizeof product))
		return 0;
	url += sizeof server - 1;
	if (!strncmp(url, "getallfile?", 11)) {
		snprintf(path, sizeof path, FIRMWARE "/%s/list.json", product);
	} else if (!query_value(url, "product_version", version, sizeof version)) {
		return 0;
	} else if (!strncmp(url, "download?", 9)) {
		snprintf(path, sizeof path, FIRMWARE "/%s/%s/%s.cfg.sig", product, version, product);
	} else if (!strncmp(url, "firmware?", 9) && query_value(url, "filename", name, sizeof name)) {
		snprintf(path, sizeof path, FIRMWARE "/%s/%s/%s", product, version, name);
		redirect = 1;
	} else {
		return 0;
	}
	if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES)
		return 0;
	if (redirect)
		snprintf(local, size, "http://127.0.0.1:%d%s", server_port, path + sizeof FIRMWARE - 1);
	else
		snprintf(local, size, "file:///%s", path);
	return 1;
}

static void *THISCALL get_hook(void *manager, const qt_object *request)
{
	char local[MAX_PATH + 32];
	qt_object url, bytes, copy;
	void *reply;
	int found;

	qt.request_url(request, &url);
	qt.url_encoded(&url, &bytes, 0x1f00000 /* QUrl::FullyEncoded */);
	found = local_address(qt.bytes_data(&bytes), local, sizeof local);
	qt.bytes_free(&bytes);
	qt.url_free(&url);
	if (!found)
		return qt.get(manager, request);

	qt.bytes_new(&bytes, local, -1);
	qt.url_from(&url, &bytes, 0 /* QUrl::TolerantMode */);
	qt.request_copy(&copy, request);
	qt.request_set_url(&copy, &url);
	reply = qt.get(manager, &copy);
	qt.request_free(&copy);
	qt.url_free(&url);
	qt.bytes_free(&bytes);
	return reply;
}

static void write_jump(uint8_t *at, const void *to)
{
	int32_t distance = (int32_t)((const uint8_t *)to - (at + 5));
	at[0] = 0xe9;
	memcpy(at + 1, &distance, sizeof distance);
}

void firmware_redirect(void)
{
	/* mov eax, [ecx]; push esi; mov esi, [ecx + 4]: moved to a place of their own, before a jump back */
	static const uint8_t expected[] = {0x8b, 0x01, 0x56, 0x8b, 0x71, 0x04};
	HMODULE core = GetModuleHandleA("Qt5Core.dll"), network = GetModuleHandleA("Qt5Network.dll");
	uint8_t *get, *moved;
	DWORD old;

	if (GetFileAttributesA(FIRMWARE) == INVALID_FILE_ATTRIBUTES || !core || !network)
		return;
#define IMPORT(dll, member, symbol) \
	if (!(qt.member = (void *)GetProcAddress(dll, symbol))) \
		goto unknown
	IMPORT(network, request_copy, "??0QNetworkRequest@@QAE@ABV0@@Z");
	IMPORT(network, request_free, "??1QNetworkRequest@@QAE@XZ");
	IMPORT(network, request_url, "?url@QNetworkRequest@@QBE?AVQUrl@@XZ");
	IMPORT(network, request_set_url, "?setUrl@QNetworkRequest@@QAEXABVQUrl@@@Z");
	IMPORT(core, url_encoded, "?toEncoded@QUrl@@QBE?AVQByteArray@@V?$QUrlTwoFlags@W4UrlFormattingOption@"
				  "QUrl@@W4ComponentFormattingOption@2@@@@Z");
	IMPORT(core, url_from, "?fromEncoded@QUrl@@SA?AV1@ABVQByteArray@@W4ParsingMode@1@@Z");
	IMPORT(core, url_free, "??1QUrl@@QAE@XZ");
	IMPORT(core, bytes_new, "??0QByteArray@@QAE@PBDH@Z");
	IMPORT(core, bytes_data, "?constData@QByteArray@@QBEPBDXZ");
	IMPORT(core, bytes_free, "??1QByteArray@@QAE@XZ");
	get = (void *)GetProcAddress(network, "?get@QNetworkAccessManager@@QAEPAVQNetworkReply@@ABVQNetworkRequest@@@Z");
	if (!get || memcmp(get, expected, sizeof expected) || !start_server())
		goto unknown;
	moved = VirtualAlloc(NULL, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
	if (!moved || !VirtualProtect(get, 5, PAGE_EXECUTE_READWRITE, &old))
		goto unknown;
	memcpy(moved, expected, sizeof expected);
	write_jump(moved + sizeof expected, get + sizeof expected);
	qt.get = (void *)moved;
	write_jump(get, (void *)get_hook);
	VirtualProtect(get, 5, old, &old);
	FlushInstructionCache(GetCurrentProcess(), get, 5);
	return;
unknown:
	fprintf(stderr, "firmware folder: does not work with this version of the app, DJI's server is used\n");
}
