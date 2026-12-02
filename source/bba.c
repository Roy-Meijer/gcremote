/* bba.c - picks the Broadband Adapter driver: libogc2's own (built from lib/libogc2 as std_bba_*)
 * or bba_fast.c, by [network] fast_driver in config.ini. */
#include "lwip/opt.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"

err_t std_bba_init(struct netif *dev);
void std_bba_process(struct pbuf *p, struct netif *dev);
err_t fast_bba_init(struct netif *dev);

int bba_fast;

err_t bba_init(struct netif *dev) { return bba_fast ? fast_bba_init(dev) : std_bba_init(dev); }
void bba_process(struct pbuf *p, struct netif *dev) { std_bba_process(p, dev); }
