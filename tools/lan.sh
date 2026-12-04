#!/bin/sh
set -eu
# The two emulator TAPs and all service addresses live in this container's
# private network namespace. The helper has no external network interface.
ip link add solin0 type bridge
ip address add 10.0.0.254/24 dev solin0
ip link set solin0 up
for tap in solin-a solin-b; do
    ip tuntap add dev "$tap" mode tap user 0
    ip link set "$tap" master solin0
    ip link set "$tap" up
done
exec dnsmasq --keep-in-foreground --no-resolv --no-hosts --bind-interfaces \
    --interface=solin0 --local=/solin.test/ --host-record=files.solin.test,10.0.0.2 \
    --host-record=web.solin.test,10.0.0.2 --host-record=git.solin.test,10.0.0.254 \
    --dhcp-range=10.0.0.10,10.0.0.63,255.255.255.0,2m \
    --dhcp-host=52:54:00:53:00:01,10.0.0.11 --dhcp-host=52:54:00:53:00:02,10.0.0.2 \
    --dhcp-option=3,10.0.0.254 --dhcp-option=6,10.0.0.254 \
    --dhcp-option=58,20 --dhcp-option=59,50 --log-dhcp --log-facility=-
