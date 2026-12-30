/*
 * CarPlay wireless - Cinemo option policy.
 *
 * The stock CarPlay service creates its Cinemo configuration with the AirPlay
 * server disabled and with only the USB network interfaces in the Bonjour
 * filter.  The policy is kept separate from the LD_PRELOAD wrapper so it can
 * be checked on the host.
 */

#ifndef NWR_CARPLAY_WIRELESS_CINEMO_POLICY_H
#define NWR_CARPLAY_WIRELESS_CINEMO_POLICY_H

#include <stddef.h>
#include <string.h>

#define NWR_CARPLAY_WIRELESS_DEFAULT_NIC_FILTER "usb0,usb1,unifi1"

static inline int nwr_carplay_wireless_cinemo_option(const char *key,
                                             const char *current,
                                             const char *filter,
                                             const char **replacement)
{
    if (replacement == NULL) {
        return 0;
    }
    *replacement = current;
    if (key == NULL) {
        return 0;
    }
    if (strcmp(key, "CINEMO_OPTION_CARPLAY_SERVER_ENABLE") == 0) {
        *replacement = "TRUE";
        return 1;
    }
    if (strcmp(key, "CINEMO_OPTION_CARPLAY_BONJOUR_NIC_FILTER") == 0 ||
        strcmp(key, "CINEMO_OPTION_CARPLAY_BONJOUR_DIRECT_LINK_NIC") == 0) {
        *replacement = (filter != NULL && *filter != '\0')
                           ? filter
                           : NWR_CARPLAY_WIRELESS_DEFAULT_NIC_FILTER;
        return 1;
    }
    return 0;
}

#endif
