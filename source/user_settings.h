/* wolfSSL / wolfSSH configuration for gcremote on the GameCube (PowerPC 750, big endian, no OS). */
#ifndef GCREMOTE_USER_SETTINGS_H
#define GCREMOTE_USER_SETTINGS_H

/* platform: only byte order and type sizes differ in the host build (GCREMOTE_HOST_BUILD) */
#ifndef GCREMOTE_HOST_BUILD
#define BIG_ENDIAN_ORDER
#define WOLFSSL_GENERAL_ALIGNMENT 4
#define SIZEOF_LONG 4
#define SIZEOF_LONG_LONG 8
#endif
#define WOLFSSL_WOLFSSH              /* the extras wolfSSH needs from wolfCrypt */
#define NO_FILESYSTEM
#define NO_WRITEV
#define NO_MAIN_DRIVER
#define NO_DEV_RANDOM
#define WOLFSSL_SMALL_STACK          /* threads have 128 KB stacks: big buffers go on the heap */
#define SINGLE_THREADED              /* no crypto object is shared between sessions; malloc is thread-safe */

/* randomness: the console has no hardware generator; ssh_port.c collects timing jitter */
#define HAVE_HASHDRBG
#define CUSTOM_RAND_GENERATE_SEED gcremote_rand_seed
int gcremote_rand_seed(unsigned char *output, unsigned int sz);

/* what SSH needs */
#define WOLFSSL_SHA512
#define WOLFSSL_SHA384
#define HAVE_AESGCM
#define WOLFSSL_AES_COUNTER
#define WOLFSSL_AES_DIRECT
#define HAVE_CURVE25519
#define HAVE_ED25519
#define WOLFSSL_ED25519_STREAMING_VERIFY
#define HAVE_ECC
#define ECC_TIMING_RESISTANT
#define TFM_TIMING_RESISTANT
#define WOLFSSL_KEY_GEN              /* host key is generated on the console */
#define WOLFSSL_SP_MATH_ALL
#define WOLFSSL_HAVE_SP_ECC
#define HAVE_HKDF

/* what HTTPS (wget, update) needs: a TLS 1.2/1.3 client that checks certificates */
#define NO_WOLFSSL_SERVER
#define WOLFSSL_TLS13
#define HAVE_TLS_EXTENSIONS
#define HAVE_SNI
#define HAVE_SUPPORTED_CURVES
#define HAVE_EXTENDED_MASTER
#define WC_RSA_PSS
#define WC_RSA_BLINDING
#define HAVE_CHACHA
#define HAVE_POLY1305
#define WOLFSSL_USER_IO              /* TLS sockets too go through net_* (https_impl.h) */
#define WOLFSSL_NO_SOCK              /* no BSD sockets on the console */
#define SP_INT_BITS 4096             /* RSA roots up to 4096 bits (ISRG Root X1 and others) */
#define XTIME(t) gcremote_time(t)    /* certificates are checked against UTC; the console clock runs local */
#include <time.h>
time_t gcremote_time(time_t *t);

/* not needed */
#define NO_DH
#define NO_DSA
#define NO_RC4
#define NO_MD4
#define NO_MD5
#define NO_DES3
#define NO_PSK
#define NO_OLD_TLS
#define NO_PWDBASED
#define NO_PKCS12
#define NO_PKCS8
/* NO_CERTS stays off: wolfSSH needs the PEM/DER key helpers inside that block */
#define NO_SESSION_CACHE
#define WOLFSSL_NO_SHAKE128
#define WOLFSSL_NO_SHAKE256

/* wolfSSH */
#define WOLFSSH_ALLOW_USERAUTH_NONE  /* no password set: log in without one */
#define WOLFSSH_USER_IO              /* sockets are libogc's net_* calls, plugged in from ssh_impl.h */
#define WOLFSSH_TERM                 /* pty requests and window size changes */
#define NO_TERMIOS                   /* no local tty on the console */
#define WOLFSSH_NO_DH
#define WOLFSSH_NO_RSA
#define WOLFSSH_NO_AES_CBC
#define WOLFSSH_NO_HMAC_SHA1
#define WOLFSSH_NO_HMAC_SHA1_96
#define WOLFSSH_NO_SHA1_SOFT_DISABLE
#define WOLFSSH_NO_NISTP384
#define WOLFSSH_NO_NISTP521

#endif
