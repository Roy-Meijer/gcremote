/* Reads len bytes at offset off of a file over SMB with libsmb2 (smbclient cannot read at an offset) and prints how many
 * bytes came back, or "error <text>". usage: smb_pread <host:port> <share> <path> <offset> <len> */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <smb2/smb2.h>
#include <smb2/libsmb2.h>

int main(int argc, char **argv)
{
	if (argc != 6) { fprintf(stderr, "usage: smb_pread <host:port> <share> <path> <offset> <len>\n"); return 2; }
	struct smb2_context *smb2 = smb2_init_context();
	if (!smb2) return 2;
	smb2_set_user(smb2, "gc");
	smb2_set_password(smb2, "gamecube");
	if (smb2_connect_share(smb2, argv[1], argv[2], "gc") < 0) { printf("error connect %s\n", smb2_get_error(smb2)); return 1; }
	struct smb2fh *fh = smb2_open(smb2, argv[3], O_RDONLY);
	if (!fh) { printf("error open %s\n", smb2_get_error(smb2)); return 1; }
	uint32_t len = (uint32_t)strtoul(argv[5], NULL, 0);
	uint8_t *buf = malloc(len);
	int n = smb2_pread(smb2, fh, buf, len, strtoull(argv[4], NULL, 0));
	if (n < 0) printf("error read %s\n", smb2_get_error(smb2));
	else printf("%d\n", n);
	smb2_close(smb2, fh);
	smb2_disconnect_share(smb2);
	smb2_destroy_context(smb2);
	free(buf);
	return n < 0;
}
