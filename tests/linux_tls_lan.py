"""Private DNS and test certificate setup for Linux guest applications."""
from contextlib import contextmanager
from pathlib import Path
import subprocess
import uuid

from linux_compat import DOCKER, ROOT
from shell_tools import IMAGE, boot


def configure_guest(volume, address):
    with boot(volume) as guest:
        assert guest(f"write /etc/network.conf static {address} 255.255.255.0 "
                     "0.0.0.0 10.0.0.254") == ""


@contextmanager
def lan_service():
    subprocess.run(["docker", "build", "--platform", "linux/arm64", "-f",
                    ROOT / "tools/lan.Dockerfile", "-t", "solin-lan", ROOT],
                   check=True, stdout=subprocess.DEVNULL)
    name = "solin-tls-lan-" + uuid.uuid4().hex
    subprocess.run(["docker", "run", "-d", "--rm", "--name", name, "--network", "none",
                    "--cap-add", "NET_ADMIN", "--device", "/dev/net/tun", "solin-lan"],
                   check=True, stdout=subprocess.DEVNULL)
    try:
        yield name
    finally:
        subprocess.run(["docker", "rm", "-f", name], check=True, stdout=subprocess.DEVNULL)


def certificates(directory, hostname):
    ca, ca_key = directory / "ca.pem", directory / "ca.key"
    cert, key, csr = (directory / name for name in ("server.pem", "server.key", "server.csr"))
    ca_config = directory / "ca.cnf"
    ca_config.write_text("[req]\ndistinguished_name = ca_dn\nprompt = no\nx509_extensions = ca_ext\n"
                         "[ca_dn]\nCN = Solin HTTPS test CA\n"
                         "[ca_ext]\nbasicConstraints = critical,CA:TRUE\n"
                         "keyUsage = critical,keyCertSign,cRLSign\n")
    extensions = directory / "server.ext"
    extensions.write_text("basicConstraints = critical,CA:FALSE\n"
                          "keyUsage = critical,digitalSignature,keyEncipherment\n"
                          f"extendedKeyUsage = serverAuth\nsubjectAltName = DNS:{hostname}\n")
    for args in (
        ["req", "-new", "-x509", "-nodes", "-newkey", "rsa:2048", "-days", "2",
         "-config", ca_config, "-keyout", ca_key, "-out", ca],
        ["req", "-new", "-nodes", "-newkey", "rsa:2048", "-subj", f"/CN={hostname}",
         "-keyout", key, "-out", csr],
        ["x509", "-req", "-in", csr, "-CA", ca, "-CAkey", ca_key, "-CAcreateserial",
         "-out", cert, "-days", "2", "-extfile", extensions],
    ):
        result = subprocess.run(["openssl", *args], capture_output=True)
        assert result.returncode == 0, result.stderr.decode()
    return ca, cert, key


def install_files(volume, mapping):
    for destination, source in mapping.items():
        source = Path(source).resolve()
        subprocess.run(DOCKER + ["-v", f"{volume}:/data", "-v", f"{source}:/fixture:ro",
                                 IMAGE, "install-file", destination, "/fixture"], check=True)
