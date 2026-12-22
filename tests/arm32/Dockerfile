# Cross compiler (the same GCC major version as VitaSDK) and qemu-user for scripts/arm32_tests.sh.
FROM ubuntu:26.04
RUN dpkg --add-architecture armhf \
 && sed -i "s/^Types: deb$/&\nArchitectures: $(dpkg --print-architecture)/" /etc/apt/sources.list.d/ubuntu.sources \
 && printf 'Types: deb\nURIs: http://ports.ubuntu.com/ubuntu-ports/\nSuites: resolute resolute-updates resolute-security\nComponents: main universe\nArchitectures: armhf\nSigned-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg\n' \
    > /etc/apt/sources.list.d/armhf.sources \
 && apt-get update \
 && apt-get install -y --no-install-recommends cmake ninja-build git python3 python3-numpy zlib1g-dev:armhf \
    gcc-arm-linux-gnueabihf g++-arm-linux-gnueabihf qemu-user \
 && rm -rf /var/lib/apt/lists/*
# -fshort-enums would make the red-black tree colour one byte, while the compiled libstdc++ reads four.
RUN sed -i 's/enum _Rb_tree_color {/enum _Rb_tree_color : int {/' /usr/arm-linux-gnueabihf/include/c++/*/bits/stl_tree.h \
 && grep -rq '_Rb_tree_color : int' /usr/arm-linux-gnueabihf/include/c++/*/bits/stl_tree.h
