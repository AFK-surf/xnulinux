// SPDX-License-Identifier: APSL-2.0
// ifcfg <interface> <address> <netmask>: give the interface an IPv4 address and bring it up. The hosted PureDarwin root has
// no ifconfig; the VM's network test runs this, then ping.
#include <arpa/inet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static void sin_set(struct sockaddr_in *s, const char *a)
{
	memset(s, 0, sizeof(*s));
	s->sin_len = sizeof(*s);
	s->sin_family = AF_INET;
	if (inet_pton(AF_INET, a, &s->sin_addr) != 1) {
		fprintf(stderr, "ifcfg: not an IPv4 address: %s\n", a);
		_exit(2);
	}
}

int main(int argc, char **argv)
{
	if (argc != 4) {
		fprintf(stderr, "usage: ifcfg interface address netmask\n");
		return 2;
	}
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) {
		perror("ifcfg: socket");
		return 1;
	}
	struct ifaliasreq ra;
	memset(&ra, 0, sizeof(ra));
	strlcpy(ra.ifra_name, argv[1], sizeof(ra.ifra_name));
	sin_set((struct sockaddr_in *)&ra.ifra_addr, argv[2]);
	sin_set((struct sockaddr_in *)&ra.ifra_mask, argv[3]);
	if (ioctl(fd, SIOCAIFADDR, &ra) < 0) {
		perror("ifcfg: SIOCAIFADDR");
		return 1;
	}
	struct ifreq r;
	memset(&r, 0, sizeof(r));
	strlcpy(r.ifr_name, argv[1], sizeof(r.ifr_name));
	if (ioctl(fd, SIOCGIFFLAGS, &r) < 0) {
		perror("ifcfg: SIOCGIFFLAGS");
		return 1;
	}
	r.ifr_flags |= IFF_UP;
	if (ioctl(fd, SIOCSIFFLAGS, &r) < 0) {
		perror("ifcfg: SIOCSIFFLAGS");
		return 1;
	}
	printf("ifcfg: %s %s/%s up\n", argv[1], argv[2], argv[3]);
	return 0;
}
