"""Serve validated HTTPS from Alpine ARM64 Nginx to Alpine curl on a second Solin VM."""
from pathlib import Path
import tempfile

from http_tools import wait_text
from linux_compat import extract
from linux_runtime_apps import installed
from linux_tls_lan import certificates, configure_guest, install_files, lan_service
from milestones import background
from shell_tools import boot


HOST = "web.solin.test"
PORT = 8443
BODY = b"Hello from Solin\n"
CURL = "run /bin/curl -q -4 --http1.1 --noproxy '*' -fsS --max-time 10"
NGINX = "run /bin/nginx -p / -c /etc/https-nginx.conf -e /nginx.log"
CONFIG = f"""daemon off;
master_process off;
user root root;
pid /nginx.pid;
error_log /nginx.log notice;
events {{
    worker_connections 8;
}}
http {{
    access_log off;
    client_body_temp_path /nginx-client;
    proxy_temp_path /nginx-proxy;
    fastcgi_temp_path /nginx-fastcgi;
    uwsgi_temp_path /nginx-uwsgi;
    scgi_temp_path /nginx-scgi;
    server {{
        listen {PORT} ssl;
        server_name {HOST};
        ssl_certificate /etc/https-server.pem;
        ssl_certificate_key /etc/https-server.key;
        location = /hello.txt {{
            root /https-site;
        }}
    }}
}}
"""


def check_https(client, server, output):
    version = server("run /bin/nginx -v")
    assert version.startswith("nginx version: nginx/"), version
    version = client("run /bin/curl --version")
    assert version.startswith("curl ") and "aarch64-alpine-linux-musl" in version, version
    assert server("echo > /nginx.log") == ""
    pid = background(server, NGINX)
    wait_text(server, "cat /nginx.log", 'using the "epoll" event method')

    url = f"https://{HOST}:{PORT}/hello.txt"
    reply = client(f"{CURL} {url}")
    assert "curl: (60)" in reply and "unable to get local issuer certificate" in reply, reply
    assert reply.endswith("Program exited with status 60\n"), reply

    trusted = f"{CURL} --cacert /etc/https-ca.pem"
    reply = client(f"{trusted} https://files.solin.test:{PORT}/hello.txt")
    assert "curl: (60)" in reply and "subject name" in reply, reply
    assert reply.endswith("Program exited with status 60\n"), reply

    reply = client(f"{trusted} -o {output} {url}")
    assert reply == "", (reply, server("cat /nginx.log"), server("ps"))
    assert client("cat " + output).encode() == BODY
    assert server("kill " + pid) == ""
    assert all("consistent" in guest("fsck") for guest in (client, server))


def main():
    with installed("runtime-curl") as client_disk, installed("nginx") as server_disk, \
            tempfile.TemporaryDirectory(prefix="solin-nginx-") as temp:
        configure_guest(client_disk, "10.0.0.11")
        configure_guest(server_disk, "10.0.0.2")
        directory = Path(temp)
        ca, cert, key = certificates(directory, HOST)
        config, body = directory / "nginx.conf", directory / "body"
        config.write_text(CONFIG)
        body.write_bytes(BODY)
        with boot(server_disk) as server:
            assert server("mkdir /https-site") == ""
        install_files(server_disk, {"/etc/https-server.pem": cert, "/etc/https-server.key": key,
                                    "/etc/https-nginx.conf": config, "/https-site/hello.txt": body})
        install_files(client_disk, {"/etc/https-ca.pem": ca})
        with lan_service() as service:
            for output in ("/https-first", "/https-after-reboot"):
                with boot(client_disk, peer="lan-a", lan=service) as client, \
                        boot(server_disk, peer="lan-b", lan=service) as server:
                    check_https(client, server, output)
                assert extract(client_disk, output) == BODY
    print("Stock Nginx and curl passed certificate and hostname verification across two Solin VMs "
          "before and after a cold boot.")


if __name__ == "__main__":
    main()
