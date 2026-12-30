/* Validate the system policy before an administrator publishes it. */
#include "config.h"
#include "rail-access.h"
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>

int main(int argc, char **argv)
{
	struct ra_policy p;
	bool ok = true;

	if (argc == 2 && !strcmp(argv[1], "--ready")) {
		struct sockaddr_un addr = {.sun_family = AF_UNIX,
			.sun_path = "/run/weston-rail-broker.sock"};
		struct timeval timeout = {.tv_sec = 5};
		char reply[16] = {0};
		int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
		if (fd < 0) return 1;
		setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
		ok = connect(fd, (struct sockaddr *)&addr, sizeof addr) == 0 &&
			send(fd, "POLICY\n", 7, MSG_NOSIGNAL) == 7;
		if (ok) {
			shutdown(fd, SHUT_WR);
			ok = recv(fd, reply, sizeof reply, MSG_WAITALL) == 5 &&
				!strcmp(reply, "OK 2\n");
		}
		close(fd);
		if (!ok) fprintf(stderr, "Update and restart weston-rail-broker first.\n");
		return ok ? 0 : 1;
	}
	if (argc != 3 || strcmp(argv[1], "--validate")) {
		fprintf(stderr, "usage: weston-rail-access --validate FILE | --ready\n");
		return 2;
	}
	if (!ra_load(argv[2], &p)) {
		fprintf(stderr, "Invalid access policy (syntax, duplicate alias/group or missing reference).\n");
		return 1;
	}
	if (p.web_set && !ra_match(p.web_groups, NULL, 0, true)) {
		fprintf(stderr, "Unknown group in web-groups: %s\n", p.web_groups);
		ok = false;
	}
	if (p.rdp_set && !ra_match(p.rdp_groups, NULL, 0, true)) {
		fprintf(stderr, "Unknown group in rdp-groups: %s\n", p.rdp_groups);
		ok = false;
	}
	for (size_t i = 0; i < p.ngroups; i++)
		if (!ra_match(p.groups[i].groups, NULL, 0, true)) {
			fprintf(stderr, "Unknown NSS group in application group %s: %s\n",
				p.groups[i].name, p.groups[i].groups);
			ok = false;
		}
	for (size_t i = 0; i < p.napps; i++)
		if (p.apps[i].has_groups && !ra_match(p.apps[i].groups, NULL, 0, true)) {
			fprintf(stderr, "Unknown NSS group in application %s: %s\n",
				p.apps[i].name, p.apps[i].groups);
			ok = false;
		}
	ra_free(&p);
	return ok ? 0 : 1;
}
