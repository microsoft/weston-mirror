/* Shared RemoteApp authorization policy (MIT, like Weston).
 * The root-owned apps.conf is read anew for each authorization. NSS supplies
 * primary and supplementary groups (including AD groups exposed by NSS).
 */
#ifndef WESTON_RAIL_ACCESS_H
#define WESTON_RAIL_ACCESS_H
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <pwd.h>
#include <grp.h>
#include <unistd.h>
#include <sys/types.h>

#define RA_CONF "/etc/weston-rail/apps.conf"
#define RA_GROUPS 2048
struct ra_app {
	char name[128], command[2048], group[128], groups[RA_GROUPS];
	bool has_groups, client_arguments, has_arguments, has_group;
};
struct ra_group {
	char name[128], groups[RA_GROUPS];
	bool has_groups;
};
struct ra_policy {
	struct ra_app *apps;
	struct ra_group *groups;
	size_t napps, ngroups;
	char web_groups[RA_GROUPS], rdp_groups[RA_GROUPS];
	bool web_set, rdp_set, app_policy, app_policy_set, access_set;
};

static inline char *ra_trim(char *s)
{
	while (*s && strchr(" \t\r\n", *s)) s++;
	char *end = s + strlen(s);
	while (end > s && strchr(" \t\r\n", end[-1])) *--end = 0;
	return s;
}
static inline bool ra_name(const char *s)
{
	return *s && strlen(s) < 128 &&
		strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") == strlen(s);
}
static inline bool ra_copy(char *out, size_t n, const char *s)
{
	if (strlen(s) >= n) return false;
	strcpy(out, s);
	return true;
}
static inline bool ra_key(char *out, size_t n, const char *s, bool *seen)
{
	if (*seen || !ra_copy(out, n, s)) return false;
	*seen = true;
	return true;
}
static inline void ra_free(struct ra_policy *p)
{
	free(p->apps); free(p->groups);
	memset(p, 0, sizeof *p);
}
static inline const struct ra_group *ra_find_group(const struct ra_policy *p, const char *name)
{
	for (size_t i = 0; i < p->ngroups; i++)
		if (!strcasecmp(p->groups[i].name, name)) return &p->groups[i];
	return NULL;
}
static inline const struct ra_app *ra_find_app(const struct ra_policy *p, const char *name)
{
	for (size_t i = 0; i < p->napps; i++)
		if (!strcasecmp(p->apps[i].name, name)) return &p->apps[i];
	return NULL;
}

/* Empty is deny; '*' is explicitly unrestricted, never a list member.
 * Resolve all names, even after a match: a misspelt/unknown group is not
 * accidentally accepted. Names may contain spaces and domain separators.
 */
static inline bool ra_match(const char *list, const gid_t *gids, int count, bool validate)
{
	if (!strcmp(list, "*")) return true;
	if (!*list) return validate;
	char *copy = strdup(list), *rest = copy, *part;
	bool matched = false, ok = copy != NULL;
	while (ok && (part = strsep(&rest, ",")) != NULL) {
		struct group gr, *result = NULL;
		char *buf = malloc(262144);
		part = ra_trim(part);
		if (!buf || !*part || strchr(part, '*') ||
		    getgrnam_r(part, &gr, buf, 262144, &result) || !result) {
			ok = false;
		} else {
			for (int i = 0; i < count; i++)
				if (gids[i] == gr.gr_gid) matched = true;
		}
		free(buf);
	}
	free(copy);
	return ok && (validate || matched);
}

static inline bool ra_syntax_list(const char *list)
{
	if (!*list || !strcmp(list, "*")) return true;
	char *copy = strdup(list), *rest = copy, *part;
	bool ok = copy != NULL;
	while (ok && (part = strsep(&rest, ",")) != NULL)
		if (!*ra_trim(part) || strchr(part, '*')) ok = false;
	free(copy);
	return ok;
}

static inline bool ra_load(const char *path, struct ra_policy *p)
{
	FILE *f = fopen(path, "re");
	char line[8192];
	enum { OTHER, ACCESS, APP, GROUP } section = OTHER;
	bool ok = f != NULL;
	memset(p, 0, sizeof *p);
	if (!f) return false;
	while (ok && fgets(line, sizeof line, f)) {
		if (!strchr(line, '\n') && !feof(f)) { ok = false; break; }
		char *l = ra_trim(line), *eq, *k, *v;
		if (!*l || *l == '#' || *l == ';') continue;
		if (*l == '[') {
			section = OTHER;
			if (!strcmp(l, "[access]")) {
				if (p->access_set) { ok = false; break; }
				p->access_set = true; section = ACCESS;
			} else if (!strcmp(l, "[app]")) {
				void *next = realloc(p->apps, (p->napps + 1) * sizeof *p->apps);
				if (!next) { ok = false; break; }
				p->apps = next; memset(&p->apps[p->napps++], 0, sizeof *p->apps);
				section = APP;
			} else if (!strcmp(l, "[app-group]")) {
				void *next = realloc(p->groups, (p->ngroups + 1) * sizeof *p->groups);
				if (!next) { ok = false; break; }
				p->groups = next; memset(&p->groups[p->ngroups++], 0, sizeof *p->groups);
				p->app_policy = true; section = GROUP;
			} else if (l[strlen(l)-1] != ']') ok = false;
			continue;
		}
		eq = strchr(l, '=');
		if (!eq) { if (section != OTHER) ok = false; continue; }
		*eq = 0; k = ra_trim(l); v = ra_trim(eq + 1);
		if (section == ACCESS) {
			if (!strcmp(k, "web-groups")) ok = ra_key(p->web_groups, sizeof p->web_groups, v, &p->web_set);
			else if (!strcmp(k, "rdp-groups")) ok = ra_key(p->rdp_groups, sizeof p->rdp_groups, v, &p->rdp_set);
			else if (!strcmp(k, "app-policy")) {
				ok = !p->app_policy_set && !strcmp(v, "required");
				p->app_policy_set = p->app_policy = true;
			} else ok = false;
		} else if (section == GROUP) {
			struct ra_group *g = &p->groups[p->ngroups-1];
			if (!strcmp(k, "name")) ok = !*g->name && ra_name(v) && ra_copy(g->name, sizeof g->name, v);
			else if (!strcmp(k, "allowed-groups")) ok = ra_key(g->groups, sizeof g->groups, v, &g->has_groups);
			else ok = false;
		} else if (section == APP) {
			struct ra_app *a = &p->apps[p->napps-1];
			if (!strcmp(k, "name")) ok = !*a->name && ra_name(v) && ra_copy(a->name, sizeof a->name, v);
			else if (!strcmp(k, "command")) ok = !*a->command && *v && ra_copy(a->command, sizeof a->command, v);
			else if (!strcmp(k, "group")) {
				ok = ra_key(a->group, sizeof a->group, v, &a->has_group) && ra_name(v);
				p->app_policy = true;
			} else if (!strcmp(k, "allowed-groups")) {
				ok = ra_key(a->groups, sizeof a->groups, v, &a->has_groups);
				p->app_policy = true;
			} else if (!strcmp(k, "client-arguments")) {
				ok = !a->has_arguments;
				a->has_arguments = true;
				a->client_arguments = !strcasecmp(v, "true") || !strcasecmp(v, "yes") || !strcmp(v, "1") || !strcasecmp(v, "on");
			}
		}
	}
	ok = ok && !ferror(f);
	fclose(f);
	for (size_t i = 0; ok && i < p->ngroups; i++) {
		struct ra_group *g = &p->groups[i];
		ok = *g->name && g->has_groups && ra_syntax_list(g->groups) && ra_find_group(p, g->name) == g;
	}
	for (size_t i = 0; ok && i < p->napps; i++) {
		struct ra_app *a = &p->apps[i];
		ok = *a->name && *a->command && ra_find_app(p, a->name) == a &&
			(!a->has_group || ra_find_group(p, a->group)) &&
			(!a->has_groups || ra_syntax_list(a->groups));
	}
	ok = ok && (!p->web_set || ra_syntax_list(p->web_groups)) &&
		(!p->rdp_set || ra_syntax_list(p->rdp_groups));
	if (!ok) ra_free(p);
	return ok;
}

struct ra_identity { gid_t *gids; int count; };
static inline bool ra_identity(const char *user, uid_t uid, struct ra_identity *id)
{
	struct passwd pw, *result = NULL;
	char *buf = malloc(262144);
	int n = 16, rc;
	memset(id, 0, sizeof *id);
	if (!buf) return false;
	rc = user ? getpwnam_r(user, &pw, buf, 262144, &result) :
		     getpwuid_r(uid, &pw, buf, 262144, &result);
	if (rc || !result || pw.pw_uid == 0) { free(buf); return false; }
	gid_t *gids = malloc(n * sizeof *gids);
	if (!gids) { free(buf); return false; }
	if (getgrouplist(pw.pw_name, pw.pw_gid, gids, &n) < 0) {
		if (n < 1 || n > 65536) { free(gids); free(buf); return false; }
		gid_t *next = realloc(gids, n * sizeof *gids);
		if (!next) { free(gids); free(buf); return false; }
		gids = next;
		if (getgrouplist(pw.pw_name, pw.pw_gid, gids, &n) < 0) {
			free(gids); free(buf); return false;
		}
	}
	free(buf);
	id->gids = gids; id->count = n;
	return true;
}
/* Authenticate first: Winbind may refresh a cached AD access token during
 * PAM authentication. Checking the NSS groups before PAM can otherwise
 * prevent a newly added member from ever logging in to refresh the token.
 * The optional authorization callback must still succeed before admission.
 */
enum ra_login_result {
	RA_LOGIN_AUTH_FAILED,
	RA_LOGIN_ACCESS_DENIED,
	RA_LOGIN_OK
};
static inline enum ra_login_result
ra_login_check(const char *user, const char *password, const char *rhost,
	       bool (*authenticate)(const char *, const char *, const char *),
	       bool (*authorize)(const char *))
{
	if (!authenticate(user, password, rhost))
		return RA_LOGIN_AUTH_FAILED;
	if (authorize && !authorize(user))
		return RA_LOGIN_ACCESS_DENIED;
	return RA_LOGIN_OK;
}

static inline bool ra_web(const struct ra_policy *p, const struct ra_identity *id)
{
	return !p->web_set || ra_match(p->web_groups, id->gids, id->count, false);
}
/* RDP logon at the session host, like "Remote Desktop Users". Optional:
 * without rdp-groups every valid account may log on. */
static inline bool ra_rdp(const struct ra_policy *p, const struct ra_identity *id)
{
	return !p->rdp_set || ra_match(p->rdp_groups, id->gids, id->count, false);
}
static inline bool ra_allowed(const struct ra_policy *p, const struct ra_app *a, const struct ra_identity *id)
{
	if (!a) return false;
	if (a->has_group) {
		const struct ra_group *g = ra_find_group(p, a->group);
		if (!g || !ra_match(g->groups, id->gids, id->count, false)) return false;
	}
	if (a->has_groups && !ra_match(a->groups, id->gids, id->count, false)) return false;
	return !p->app_policy || a->has_group || a->has_groups;
}
static inline const char *ra_config(void)
{
	const char *path = getenv("WESTON_RAIL_APPS_CONF");
	return path && *path ? path : RA_CONF;
}
#endif
