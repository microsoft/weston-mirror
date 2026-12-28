/* Policy tests independent of FreeRDP/PAM. Use the runner's primary group. */
#include "config.h"
#include "rail-access.h"
#include <assert.h>

static bool load(const char *text, struct ra_policy *p)
{
	char path[] = "/tmp/rail-access-test.XXXXXX";
	int fd = mkstemp(path);
	assert(fd >= 0);
	FILE *f = fdopen(fd, "w");
	assert(f);
	assert(fputs(text, f) >= 0);
	assert(fclose(f) == 0);
	bool ok = ra_load(path, p);
	unlink(path);
	return ok;
}

/* Model an AD/NSS token which is stale before PAM and refreshed by a
 * successful authentication. Also verify that neither a bad password nor a
 * valid password without the required group can bypass authorization.
 */
static bool password_ok, refresh_membership, member_after_pam;
static unsigned auth_calls, policy_calls;
static bool mock_authenticate(const char *user, const char *password, const char *rhost)
{
	assert(!strcmp(user, "testuser"));
	assert(!strcmp(password, "password"));
	assert(!rhost);
	auth_calls++;
	if (password_ok && refresh_membership)
		member_after_pam = true;
	return password_ok;
}
static bool mock_authorize(const char *user)
{
	assert(!strcmp(user, "testuser"));
	assert(auth_calls == 1); /* authorization must run after authentication */
	policy_calls++;
	return member_after_pam;
}
static void test_login(void)
{
	password_ok = true;
	refresh_membership = true;
	member_after_pam = false;
	auth_calls = policy_calls = 0;
	assert(ra_login_check("testuser", "password", NULL, mock_authenticate, mock_authorize) == RA_LOGIN_OK);
	assert(auth_calls == 1 && policy_calls == 1);

	password_ok = false;
	auth_calls = policy_calls = 0;
	assert(ra_login_check("testuser", "password", NULL, mock_authenticate, mock_authorize) == RA_LOGIN_AUTH_FAILED);
	assert(auth_calls == 1 && policy_calls == 0);

	password_ok = true;
	refresh_membership = member_after_pam = false;
	auth_calls = policy_calls = 0;
	assert(ra_login_check("testuser", "password", NULL, mock_authenticate, mock_authorize) == RA_LOGIN_ACCESS_DENIED);
	assert(auth_calls == 1 && policy_calls == 1);

	auth_calls = policy_calls = 0;
	assert(ra_login_check("testuser", "password", NULL, mock_authenticate, NULL) == RA_LOGIN_OK);
	assert(auth_calls == 1 && policy_calls == 0);
}

int main(void)
{
	test_login();
	struct ra_policy p;
	gid_t gid = getgid();
	struct group *gr = getgrgid(gid);
	assert(gr);
	char group[256], config[8192];
	assert(ra_copy(group, sizeof group, gr->gr_name));
	struct ra_identity member = {.gids = &gid, .count = 1}, outsider = {0};

	assert(load("[app]\nname=x\ncommand=/bin/true\n", &p));
	assert(ra_web(&p, &member) && ra_allowed(&p, ra_find_app(&p, "X"), &outsider));
	ra_free(&p);

	snprintf(config, sizeof config,
		"[access]\nweb-groups=%s\napp-policy=required\n"
		"[app-group]\nname=office\nallowed-groups=%s\n"
		"[app]\nname=normal\ncommand=/bin/true\ngroup=office\n"
		"[app]\nname=locked\ncommand=/bin/true\ngroup=office\nallowed-groups=\n"
		"[app]\nname=open\ncommand=/bin/true\nallowed-groups=*\n"
		"[app]\nname=unassigned\ncommand=/bin/true\n",
		group, group);
	assert(load(config, &p));
	assert(ra_web(&p, &member) && !ra_web(&p, &outsider));
	assert(ra_allowed(&p, ra_find_app(&p, "normal"), &member));
	assert(!ra_allowed(&p, ra_find_app(&p, "normal"), &outsider));
	assert(!ra_allowed(&p, ra_find_app(&p, "locked"), &member));
	assert(ra_allowed(&p, ra_find_app(&p, "open"), &outsider));
	assert(!ra_allowed(&p, ra_find_app(&p, "unassigned"), &member));
	assert(!ra_allowed(&p, ra_find_app(&p, "unknown"), &member));
	ra_free(&p);

	assert(!load("[app]\nname=x\ncommand=/bin/true\ngroup=absent\n", &p));
	assert(!load("[app]\nname=x\ncommand=/bin/true\n[app]\nname=X\ncommand=/bin/false\n", &p));
	assert(!load("[access]\nweb-groups=*\nweb-groups=\n", &p));
	assert(!load("[access]\nweb-groups=*,other\n", &p));
	assert(!load("[app-group]\nname=x\n", &p));
	assert(!load("[access]\napp-policy=typo\n", &p));
	assert(!ra_match("zzzz-nonexistent-rail-test-group", member.gids, member.count, false));
	snprintf(config, sizeof config, "%s,zzzz-nonexistent-rail-test-group", group);
	assert(!ra_match(config, member.gids, member.count, false));
	assert(ra_match(group, member.gids, member.count, false));
	assert(!ra_match(group, outsider.gids, outsider.count, false));
	if (getuid() != 0) {
		struct ra_identity actual;
		assert(ra_identity(NULL, getuid(), &actual));
		assert(ra_match(group, actual.gids, actual.count, false));
		free(actual.gids);
	}
	puts("RemoteApp ACL tests passed");
	return 0;
}
