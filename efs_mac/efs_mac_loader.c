// SPDX-License-Identifier: Apache-2.0

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#define LOG_TAG "efs_mac_loader"
#include <log/log.h>

#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif
#define BTPROTO_HCI 1
#define HCI_DEV_NONE 0xffff
#define HCI_CHANNEL_CONTROL 3

#define MGMT_OP_READ_UNCONF_INDEX_LIST 0x0038
#define MGMT_OP_SET_PUBLIC_ADDRESS 0x0039
#define MGMT_EV_CMD_COMPLETE 0x0001
#define MGMT_EV_CMD_STATUS 0x0002
#define MGMT_EV_UNCONF_INDEX_ADDED 0x001d

struct sockaddr_hci {
    sa_family_t hci_family;
    unsigned short hci_dev;
    unsigned short hci_channel;
};

struct mgmt_hdr {
    uint16_t opcode;
    uint16_t index;
    uint16_t len;
} __attribute__((packed));

static bool parse_mac_file(const char *path, uint8_t mac[6]) {
    FILE *fp = fopen(path, "r");
    if (!fp)
        return false;

    char buf[64] = {0};
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    if (n < 17)
        return false;

    unsigned int b[6];
    if (sscanf(buf, "%2x:%2x:%2x:%2x:%2x:%2x",
               &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6)
        return false;

    bool all_zero = true;
    bool all_ff = true;
    for (int i = 0; i < 6; i++) {
        mac[i] = (uint8_t)b[i];
        if (mac[i] != 0x00) all_zero = false;
        if (mac[i] != 0xff) all_ff = false;
    }
    if (all_zero || all_ff || (mac[0] & 0x01))
        return false;

    return true;
}

static bool apply_wifi_mac(const uint8_t mac[6]) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
        return false;

    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, "wlan0", IFNAMSIZ - 1);

    if (ioctl(fd, SIOCGIFFLAGS, &ifr) < 0) {
        close(fd);
        return false;
    }

    bool was_up = (ifr.ifr_flags & IFF_UP) != 0;
    if (was_up) {
        ifr.ifr_flags &= ~IFF_UP;
        ioctl(fd, SIOCSIFFLAGS, &ifr);
    }

    struct ifreq hw;
    memset(&hw, 0, sizeof(hw));
    strncpy(hw.ifr_name, "wlan0", IFNAMSIZ - 1);
    hw.ifr_hwaddr.sa_family = ARPHRD_ETHER;
    memcpy(hw.ifr_hwaddr.sa_data, mac, 6);

    int ret = ioctl(fd, SIOCSIFHWADDR, &hw);
    if (ret < 0)
        ALOGW("SIOCSIFHWADDR wlan0 failed: %s", strerror(errno));
    else
        ALOGI("Applied EFS Wi-Fi MAC to wlan0");

    if (was_up) {
        ifr.ifr_flags |= IFF_UP;
        ioctl(fd, SIOCSIFFLAGS, &ifr);
    }

    close(fd);
    return ret == 0;
}

static bool send_bt_public_addr(int fd, uint16_t index, const uint8_t mac[6]) {
    struct {
        struct mgmt_hdr hdr;
        uint8_t bdaddr[6];
    } __attribute__((packed)) req;

    req.hdr.opcode = MGMT_OP_SET_PUBLIC_ADDRESS;
    req.hdr.index = index;
    req.hdr.len = 6;
    for (int i = 0; i < 6; i++)
        req.bdaddr[i] = mac[5 - i];

    if (write(fd, &req, sizeof(req)) != (ssize_t)sizeof(req)) {
        ALOGW("BT MGMT set public addr write failed: %s", strerror(errno));
        return false;
    }

    ALOGI("Applied EFS Bluetooth MAC to hci%u", index);
    return true;
}

static bool apply_bt_mac(const uint8_t mac[6], int timeout_ms) {
    int fd = -1;
    int elapsed = 0;

    while (elapsed < timeout_ms) {
        fd = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
        if (fd >= 0)
            break;
        usleep(500000);
        elapsed += 500;
    }
    if (fd < 0) {
        ALOGW("AF_BLUETOOTH socket failed: %s", strerror(errno));
        return false;
    }

    struct sockaddr_hci addr = {
        .hci_family = AF_BLUETOOTH,
        .hci_dev = HCI_DEV_NONE,
        .hci_channel = HCI_CHANNEL_CONTROL,
    };
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        ALOGW("BT MGMT bind failed: %s", strerror(errno));
        close(fd);
        return false;
    }

    struct mgmt_hdr query = {
        .opcode = MGMT_OP_READ_UNCONF_INDEX_LIST,
        .index = HCI_DEV_NONE,
        .len = 0,
    };
    write(fd, &query, sizeof(query));

    struct pollfd pfd = { .fd = fd, .events = POLLIN };
    uint8_t buf[256];

    while (elapsed < timeout_ms) {
        int r = poll(&pfd, 1, 500);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (r == 0) {
            elapsed += 500;
            continue;
        }

        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < (ssize_t)sizeof(struct mgmt_hdr))
            continue;

        struct mgmt_hdr *ev = (struct mgmt_hdr *)buf;
        if (ev->opcode == MGMT_EV_UNCONF_INDEX_ADDED) {
            bool ok = send_bt_public_addr(fd, ev->index, mac);
            close(fd);
            return ok;
        }
        if (ev->opcode == MGMT_EV_CMD_COMPLETE &&
            n >= (ssize_t)(sizeof(struct mgmt_hdr) + 5)) {
            uint16_t cmd_op = (uint16_t)(buf[6] | (buf[7] << 8));
            uint8_t status = buf[8];
            if (cmd_op == MGMT_OP_READ_UNCONF_INDEX_LIST && status == 0) {
                uint16_t count = (uint16_t)(buf[9] | (buf[10] << 8));
                if (count > 0 && n >= (ssize_t)(sizeof(struct mgmt_hdr) + 5 + 2)) {
                    uint16_t idx = (uint16_t)(buf[11] | (buf[12] << 8));
                    bool ok = send_bt_public_addr(fd, idx, mac);
                    close(fd);
                    return ok;
                }
            }
        }
    }

    close(fd);
    return false;
}

int main(void) {
    uint8_t wifi_mac[6];
    uint8_t bt_mac[6];
    bool have_wifi = parse_mac_file("/mnt/vendor/efs/wifi/.mac.info", wifi_mac) ||
                     parse_mac_file("/efs/wifi/.mac.info", wifi_mac);
    bool have_bt = parse_mac_file("/mnt/vendor/efs/bluetooth/bt_addr", bt_mac) ||
                   parse_mac_file("/efs/bluetooth/bt_addr", bt_mac);

    bool wifi_done = !have_wifi;
    for (int i = 0; i < 30 && !wifi_done; i++) {
        if (apply_wifi_mac(wifi_mac)) {
            wifi_done = true;
            break;
        }
        usleep(500000);
    }

    if (have_bt)
        apply_bt_mac(bt_mac, 15000);

    return 0;
}
