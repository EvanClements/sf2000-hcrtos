# Build environment for sf2000-hcrtos.
#
# Pinned to Ubuntu 18.04 because the MIPS32 MTI toolchain this SDK requires
# is literally packaged as "...for.MIPS32.MTI.Bare.Metal.Ubuntu-18.04.5...",
# and upstream's install-dependencies.sh is apt-based and assumes a Python 2
# + old-GCC/glibc host. Building on a modern host (tried: Arch/CachyOS) hits
# real breakage that doesn't reproduce here: the host `dtc` build fails under
# newer glibc's const-correct memchr/strrchr/basename prototypes (which
# dtc's Makefile promotes from a warning to -Werror), and python-fdt has no
# equivalent on distros that dropped Python 2 packaging. None of that should
# occur on the OS generation this SDK actually targets.
FROM ubuntu:18.04

ENV DEBIAN_FRONTEND=noninteractive

# universe/multiverse needed for genromfs and rar. Written out explicitly
# rather than patched in place, since the base image's default sources.list
# already listing (or not listing) those components isn't something to
# assume without being able to test it live.
RUN printf '%s\n' \
        'deb http://archive.ubuntu.com/ubuntu bionic main restricted universe multiverse' \
        'deb http://archive.ubuntu.com/ubuntu bionic-updates main restricted universe multiverse' \
        'deb http://archive.ubuntu.com/ubuntu bionic-security main restricted universe multiverse' \
        > /etc/apt/sources.list \
    && apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates \
        wget git \
        gcc g++ make \
        flex bison gperf \
        python python-dev python-pip \
        python3 python3-dev python3-pip python3-setuptools python3-wheel \
        unzip rar dos2unix swig clang-format \
        ninja-build rename gdb re2c ctags lzip \
        libncurses5-dev tree pkg-config cmake automake \
        lzop doxygen graphviz libssl-dev genromfs \
        xz-utils mtools mtd-utils rsync \
    && rm -rf /var/lib/apt/lists/*

# The `fdt` PyPI package is needed by build/tools/dtb2dts.py, dts2dtb.py,
# and build/scripts/fdt_get_property.py. (Not to be confused with the
# unrelated `pyfdt` package — an easy mixup we made on the host system.)
RUN pip3 install --no-cache-dir fdt

# MIPS32 MTI bare-metal toolchain, matching BR2_TARGET_CROSS in
# configs/sf2000_min_defconfig (/opt/mips32-mti-elf/2019.09-03-2/bin/).
RUN wget -q -O /tmp/toolchain.tar.gz \
        https://cloud.maschath.de/s/dDrZN4DSgJ33E3w/download/Codescape.GNU.Tools.Package.2019.09-03-2.for.MIPS32.MTI.Bare.Metal.Ubuntu-18.04.5.x86_64.tar.gz \
    && tar -xzf /tmp/toolchain.tar.gz -C /opt \
    && rm /tmp/toolchain.tar.gz

ENV PATH="/opt/mips32-mti-elf/2019.09-03-2/bin:${PATH}"

WORKDIR /workspace
