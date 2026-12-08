# ==============================================================================
# xv6-edr-mlfq Docker Environment
# ==============================================================================
FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive

# Install RISC-V Toolchain, QEMU >= 8.2, Build Essentials, Python3 & Formatter
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    gcc-riscv64-unknown-elf \
    binutils-riscv64-unknown-elf \
    qemu-system-misc \
    gdb-multiarch \
    clang-format \
    perl \
    python3 \
    python3-matplotlib \
    git \
    make \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /workspace

CMD ["make", "qemu"]
