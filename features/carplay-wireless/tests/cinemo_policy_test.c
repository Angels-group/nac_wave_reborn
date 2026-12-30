#include "../src/dipo/cinemo_policy.h"

#include <stdio.h>

static int checks;
static int failed;

static void check(int ok, const char *what)
{
    ++checks;
    if (!ok) {
        ++failed;
        printf("FAIL  %s\n", what);
    }
}

int main(void)
{
    const char *r = NULL;

    check(nwr_carplay_wireless_cinemo_option("CINEMO_OPTION_CARPLAY_SERVER_ENABLE",
                                     "FALSE", "usb0,usb1,unifi1", &r) == 1 &&
              r != NULL && strcmp(r, "TRUE") == 0,
          "enables the CarPlay server");
    check(nwr_carplay_wireless_cinemo_option("CINEMO_OPTION_CARPLAY_BONJOUR_NIC_FILTER",
                                     "usb0,usb1", "usb0,usb1,unifi1", &r) == 1 &&
              r != NULL && strcmp(r, "usb0,usb1,unifi1") == 0,
          "adds the hotspot interface to the Bonjour filter");
    check(nwr_carplay_wireless_cinemo_option("CINEMO_OPTION_CARPLAY_BONJOUR_DIRECT_LINK_NIC",
                                     "usb0,usb1", NULL, &r) == 1 &&
              r != NULL && strcmp(r, "usb0,usb1,unifi1") == 0,
          "uses the default interface list when the environment is empty");
    check(nwr_carplay_wireless_cinemo_option("CINEMO_OPTION_CARPLAY_BONJOUR_NIC_FILTER",
                                     "usb0,usb1", "usb0,unifi1", &r) == 1 &&
              r != NULL && strcmp(r, "usb0,unifi1") == 0,
          "honours an explicit interface list");
    check(nwr_carplay_wireless_cinemo_option("CINEMO_CARPLAY_MODEL", "NAC",
                                     "usb0,usb1,unifi1", &r) == 0 &&
              r != NULL && strcmp(r, "NAC") == 0,
          "leaves unrelated options unchanged");
    check(nwr_carplay_wireless_cinemo_option(NULL, "x", "y", &r) == 0 &&
              r != NULL && strcmp(r, "x") == 0,
          "ignores a null option name");

    printf("%d checks, %d failed\n", checks, failed);
    return failed == 0 ? 0 : 1;
}
