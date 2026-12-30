/* Brake against password guessing (MIT, like Weston).
 *
 * Like the account lockout of Windows, but bound to the client address, so
 * that nobody can lock out a colleague from elsewhere: after a few wrong
 * passwords the same user name is refused from the same address for some
 * minutes, and an address that tries many names is refused altogether.
 * Refused attempts are not passed to PAM and do not extend the time.
 * In memory only; the caller does the locking.
 */
#ifndef WESTON_RAIL_THROTTLE_H
#define WESTON_RAIL_THROTTLE_H
#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define RT_USER_FAILS 5		/* per user name and address */
#define RT_ADDR_FAILS 30	/* per address, all user names */
#define RT_SECONDS (5 * 60)	/* counting window and duration */
#define RT_ENTRIES 1024

struct rt_entry {
	char key[160];
	int fails;
	time_t first, until;
};
struct rt_table { struct rt_entry e[RT_ENTRIES]; };

/* user NULL: the entry of the address */
static inline void rt_key(char key[160], const char *user, const char *addr)
{
	snprintf(key, 160, "%s\n%s", addr ? addr : "", user ? user : "");
	for (char *c = key; *c; c++) *c = (char)tolower((unsigned char)*c);
}
static inline struct rt_entry *rt_find(struct rt_table *t, const char *key, time_t now)
{
	for (int i = 0; i < RT_ENTRIES; i++) {
		struct rt_entry *e = &t->e[i];
		if (!*e->key || strcmp(e->key, key)) continue;
		if (now < e->until || (!e->until && now - e->first < RT_SECONDS)) return e;
		memset(e, 0, sizeof *e);	/* expired */
		return NULL;
	}
	return NULL;
}
static inline void rt_count(struct rt_table *t, const char *key, int limit, time_t now)
{
	struct rt_entry *e = rt_find(t, key, now);
	if (!e) {
		e = &t->e[0];		/* a free entry, else the oldest */
		for (int i = 0; i < RT_ENTRIES && *e->key; i++)
			if (!*t->e[i].key || t->e[i].first < e->first) e = &t->e[i];
		memset(e, 0, sizeof *e);
		snprintf(e->key, sizeof e->key, "%s", key);
		e->first = now;
	}
	if (++e->fails >= limit && !e->until) e->until = now + RT_SECONDS;
}
/* addr NULL: unknown; then only the user name counts, never "all of them" */
static inline bool rt_blocked(struct rt_table *t, const char *user, const char *addr, time_t now)
{
	char key[160];
	struct rt_entry *e;
	rt_key(key, user, addr);
	if ((e = rt_find(t, key, now)) && e->until) return true;
	if (!addr) return false;
	rt_key(key, NULL, addr);
	return (e = rt_find(t, key, now)) && e->until;
}
static inline void rt_result(struct rt_table *t, const char *user, const char *addr, bool ok, time_t now)
{
	char key[160];
	rt_key(key, user, addr);
	if (ok) {
		/* the address keeps its count: a guesser may own one account */
		struct rt_entry *e = rt_find(t, key, now);
		if (e) memset(e, 0, sizeof *e);
		return;
	}
	rt_count(t, key, RT_USER_FAILS, now);
	if (addr) {
		rt_key(key, NULL, addr);
		rt_count(t, key, RT_ADDR_FAILS, now);
	}
}
#endif
