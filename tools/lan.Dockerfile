FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends dnsmasq-base iproute2 && rm -rf /var/lib/apt/lists/*
COPY --chmod=755 tools/lan.sh /usr/local/bin/solin-lan
ENTRYPOINT ["/usr/local/bin/solin-lan"]
