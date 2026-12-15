// rest.c - Discord's REST API (v10) with a bot's token: one kept-alive connection, rate limits honored.
// A bot is the way Discord lets other programs in: "Authorization: Bot <token>", and a User-Agent that says so.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "dc.h"
#include "json.h"
#include "net.h"

#define MAX_BODY (8u << 20)

static char g_host[128] = "discord.com"; static int g_port = 443, g_tls = 1;
void dc_rest_endpoint(const char *host, int port, int tls) { snprintf(g_host, sizeof g_host, "%s", host); g_port = port; g_tls = tls; }

struct dc_rest {
    http_client *h;
    char headers[512];
    char why[240];
};

const char *dc_strerror(int e) {
    switch (e) {
    case DC_OK: return "ok"; case DC_ENET: return "No connection to Discord"; case DC_EAUTH: return "Discord refused the token";
    case DC_EFORBIDDEN: return "Not allowed"; case DC_ENOTFOUND: return "Not found"; case DC_ERATE: return "Too many requests, try again in a moment";
    case DC_EHTTP: return "Discord answered with an error"; case DC_ECAPTCHA: return "Discord wants a captcha";
    case DC_ENOMEM: return "Out of memory"; case DC_EPARSE: return "Couldn't read Discord's answer"; case DC_ETOOBIG: return "Too large"; default: return "Error";
    }
}
const char *dc_rest_why(dc_rest *r) { return r->why; }

dc_rest *dc_rest_new(const char *token) {
    dc_rest *r = calloc(1, sizeof *r); if (!r) return NULL;
    r->h = http_new(g_host, g_port, g_tls); if (!r->h) { free(r); return NULL; }
    snprintf(r->headers, sizeof r->headers, "Authorization: Bot %s\r\nUser-Agent: " DC_AGENT "\r\nContent-Type: application/json\r\n", token);
    return r;
}
void dc_rest_free(dc_rest *r) { if (r) { http_free(r->h); free(r); } }

static void nap(double s) { struct timespec ts = {(time_t)s, (long)((s - (double)(time_t)s) * 1e9)}; nanosleep(&ts, NULL); }

static int request(dc_rest *r, const char *method, const char *path, const char *headers, const void *data, size_t dn, char **body, size_t *len) {
    char full[512]; snprintf(full, sizeof full, "/api/v10%s", path);
    if (body) *body = NULL;
    if (len) *len = 0;
    r->why[0] = 0;
    for (int attempt = 0; ; attempt++) {
        http_resp resp;
        int e = http_request(r->h, method, full, headers, data, dn, &resp, MAX_BODY);
        if (e) { snprintf(r->why, sizeof r->why, "%s", http_why(r->h)); return DC_ENET; }
        if (resp.status >= 200 && resp.status < 300) {
            if (body) { *body = resp.body; resp.body = NULL; }
            if (len) *len = resp.len;
            http_resp_free(&resp); return DC_OK;
        }
        // an error: Discord's {"message": ..., "code": ...}, or a rate limit's {"retry_after": seconds}
        char msg[160] = "", k[32]; double retry = 0; int captcha = 0;
        js j; js_init(&j, resp.body ? resp.body : "", resp.len);
        if (js_obj(&j)) while (js_key(&j, k, sizeof k)) {
            if (!strcmp(k, "message")) js_str(&j, msg, sizeof msg); else if (!strcmp(k, "retry_after")) retry = js_num(&j);
            else if (!strcmp(k, "captcha_key") || !strcmp(k, "captcha_sitekey")) { captcha = 1; js_skip(&j); } else js_skip(&j);
        }
        int status = resp.status;
        if (status == 429 && retry <= 0) { char ra[32]; if (http_header(&resp, "Retry-After", ra, sizeof ra)) retry = atof(ra); }
        http_resp_free(&resp);
        if (status == 429 && attempt < 3 && retry > 0 && retry <= 10) { nap(retry + 0.1); continue; }
        // (a webhook's or an interaction's path holds its token: not for the log)
        const char *shown = !strncmp(path, "/webhooks/", 10) ? "/webhooks/..." : !strncmp(path, "/interactions/", 14) ? "/interactions/..." : path;
        snprintf(r->why, sizeof r->why, "%s %.200s: HTTP %d%s%s", method, shown, status, msg[0] ? ": " : "", msg);
        if (captcha) return DC_ECAPTCHA;
        return status == 401 ? DC_EAUTH : status == 403 ? DC_EFORBIDDEN : status == 404 ? DC_ENOTFOUND : status == 429 ? DC_ERATE : DC_EHTTP;
    }
}
int dc_rest_get(dc_rest *r, const char *path, char **body, size_t *len) { return request(r, "GET", path, r->headers, NULL, 0, body, len); }
int dc_rest_post(dc_rest *r, const char *path, const char *json, char **body, size_t *len) {
    if (!json) json = "{}";
    return request(r, "POST", path, r->headers, json, strlen(json), body, len);
}
int dc_rest_send(dc_rest *r, const char *method, const char *path, const char *json, char **body, size_t *len) {
    return request(r, method, path, r->headers, json, json ? strlen(json) : 0, body, len);
}
// One file as a message's attachment (multipart/form-data, the part Discord calls files[0]). filename: no quotes in it.
int dc_rest_upload(dc_rest *r, const char *path, const char *filename, const char *mime, const void *data, size_t n, char **body, size_t *len) {
    uint8_t rnd[12]; char b[40] = "fruitcord", head[400], tail[64], hdrs[sizeof r->headers + 100];
    net_random(rnd, sizeof rnd); for (int i = 0; i < 12; i++) sprintf(b + 9 + 2 * i, "%02x", rnd[i]);
    int hn = snprintf(head, sizeof head, "--%s\r\nContent-Disposition: form-data; name=\"files[0]\"; filename=\"%s\"\r\nContent-Type: %s\r\n\r\n", b, filename, mime);
    int tn = snprintf(tail, sizeof tail, "\r\n--%s--\r\n", b);
    if (hn >= (int)sizeof head) return DC_EHTTP;
    char *all = malloc((size_t)hn + n + (size_t)tn); if (!all) return DC_ENOMEM;
    memcpy(all, head, (size_t)hn); memcpy(all + hn, data, n); memcpy(all + hn + n, tail, (size_t)tn);
    const char *ct = strstr(r->headers, "Content-Type:");   // (the JSON line: this request has its own)
    snprintf(hdrs, sizeof hdrs, "%.*sContent-Type: multipart/form-data; boundary=%s\r\n", ct ? (int)(ct - r->headers) : (int)strlen(r->headers), r->headers, b);
    int e = request(r, "POST", path, hdrs, all, (size_t)hn + n + (size_t)tn, body, len);
    free(all); return e;
}
