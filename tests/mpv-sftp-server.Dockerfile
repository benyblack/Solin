FROM alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f
RUN apk add --no-cache openssh-server && adduser -D cinema && passwd -d cinema && \
    mkdir -p /run/sshd /home/cinema/.ssh /home/cinema/movies
CMD ["/usr/sbin/sshd", "-D", "-e", "-h", "/server/host_key", "-o", "AllowUsers=cinema", "-o", "PasswordAuthentication=no", "-o", "KbdInteractiveAuthentication=no", "-o", "AuthorizedKeysFile=/server/authorized_keys", "-o", "Subsystem=sftp internal-sftp"]
