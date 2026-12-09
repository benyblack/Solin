#include "net-config.h"

static int start_dhcp(void)
{
    if (dhcp_client_pid() > 0)
        return 0;

    const char *args[] = {"dhcp", "--managed"};
    const struct solin_spawn_options daemon = {-1, -1, -1, 0, 0};
    if (process_spawn("/bin/dhcp", 2, args, &daemon) > 0)
        return 0;

    write_string(2, "netup: could not start /bin/dhcp.\n");
    return 1;
}

static long set_address(const struct static_config *config)
{
    struct solin_ipv4_config current;
    if (solin_ipv4_status(&current) == 0 && current.configured &&
        current.address == config->address && current.mask == config->mask &&
        current.gateway == config->gateway)
        return 0;
    return solin_ipv4_configure(config->address, config->mask, config->gateway);
}

static int apply_static(const struct static_config *config)
{
    if (set_address(config) < 0) {
        write_string(2, "netup: invalid IPv4 address, netmask or gateway.\n");
        return 1;
    }

    // Validate the settings before stopping the client. A renewal can race
    // that first update, so check the address again after the client exits.
    long pid = dhcp_client_pid();
    if (pid > 0 && process_kill(pid) < 0 && dhcp_client_pid() > 0) {
        write_string(2, "netup: could not stop the DHCP client.\n");
        return 1;
    }
    if (set_address(config) < 0) {
        write_string(2, "netup: could not apply the static address.\n");
        return 1;
    }
    if (!write_resolv_conf(config->dns)) {
        write_string(2, "netup: could not update /etc/resolv.conf.\n");
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    (void)argv;
    if (argc != 1) {
        write_string(2, "Usage: netup\n");
        return 1;
    }

    /* The launcher's isolated QEMU network has its own boot-only profile.
       The accelerated outbound profile also provides the SLIRP DNS proxy. */
    const unsigned char private_mac[] = {0x52, 0x54, 0x00, 0x53, 0x15};
    struct solin_netdev_stats device;
    if (netdev_get_stats(&device) == 0 && device.ready) {
        unsigned i = 0;
        while (i < sizeof(private_mac) && device.mac[i] == private_mac[i])
            ++i;
        if (i == sizeof(private_mac) && device.mac[5] == 3) {
            const struct static_config profile = {
                .address = 0x0a00020f, .mask = 0xffffff00, .gateway = 0x0a000202,
                .dns = 0x0a000203,
            };
            return apply_static(&profile);
        }
        if (i == sizeof(private_mac) && (device.mac[5] == 1 || device.mac[5] == 2)) {
            unsigned gateway = device.mac[5] == 2 ? 0x0a000202 : 0;
            return solin_ipv4_configure(0x0a00020f, 0xffffff00, gateway) < 0;
        }
    }
    struct static_config config;
    enum network_mode mode = read_network_config(&config);
    if (mode == NETWORK_MISSING)
        return 0;
    if (mode == NETWORK_UNREADABLE) {
        write_string(2, "netup: could not read /etc/network.conf.\n");
        return 1;
    }

    if (mode == NETWORK_INVALID) {
        write_string(2, "netup: expected 'dhcp' or 'static ADDRESS NETMASK [GATEWAY [DNS]]' in /etc/network.conf.\n");
        return 1;
    }

    struct solin_ipv4_config interface;
    if (solin_ipv4_status(&interface) < 0 || !interface.present)
        return 0;
    return mode == NETWORK_DHCP ? start_dhcp() : apply_static(&config);
}
