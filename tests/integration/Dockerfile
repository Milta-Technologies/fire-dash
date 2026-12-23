ARG BASE=debian:12
FROM ${BASE}
RUN apt-get update && apt-get install -y systemd systemd-sysv dbus-user-session libpam-systemd \
    gcc make pkg-config python3 nodejs procps curl >/dev/null
# Ubuntu also covers the build that talks to systemd over D-Bus
RUN if grep -q ubuntu /etc/os-release; then apt-get install -y libsystemd-dev >/dev/null; fi
CMD ["/sbin/init"]
