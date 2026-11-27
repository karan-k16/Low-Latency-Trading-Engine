# Linux dev image: GCC 13, DPDK 23.11, perf, Python. Source is bind-mounted at /src.
FROM ubuntu:24.04

ARG DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
      build-essential g++ cmake ninja-build pkg-config git ca-certificates curl \
      dpdk dpdk-dev libdpdk-dev libpcap-dev libnuma-dev \
      python3 python3-dev python3-venv python3-pip \
      linux-tools-common linux-tools-generic \
      iproute2 tcpdump gdb procps util-linux \
 && rm -rf /var/lib/apt/lists/*

# Docker Desktop runs a linuxkit kernel with no matching linux-tools package;
# the generic perf binary works against it, so expose that one directly.
RUN ln -sf "$(ls -d /usr/lib/linux-tools/*/perf | head -1)" /usr/local/bin/perf

RUN git clone --depth 1 https://github.com/brendangregg/FlameGraph /opt/FlameGraph

WORKDIR /src
