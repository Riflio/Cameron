#!/bin/bash
set -e

mkdir -p /APP/build-Cameron
cd /APP/build-Cameron
rm -rf -- *

/opt/QtDev/install_LinAmd64/bin/qmake /APP/Cameron.pro
make -j10 VERBOSE=1
cp -L /opt/QtDev/install_LinAmd64/lib/libQt6Core.so.6 ./
cp -L /opt/QtDev/install_LinAmd64/lib/libQt6Network.so.6 ./
cp -L /opt/openssl/lib/libcrypto.so.3 /opt/openssl/lib/libssl.so.3 ./

cp -L "$(g++-13 -print-file-name=libstdc++.so.6)" ./
cp -L "$(gcc-13 -print-file-name=libgcc_s.so.1)" ./

mkdir -p plugins-dist Plugins
cd plugins-dist
/opt/QtDev/install_LinAmd64/bin/qmake /APP/plugins-dist/CameronRecorder/CameronRecorder.pro -after "DESTDIR=/APP/build-Cameron/Plugins"
make -j10 VERBOSE=1

bash /APP/BUILD_DEB.sh
