#!/bin/bash
set -e

mkdir -p /APP/build-Cameron
cd /APP/build-Cameron
rm -rf -- *

/opt/QtDev/install_LinAmd64/bin/qmake /APP/Cameron.pro
make -j10 VERBOSE=1
cp -L /opt/QtDev/install_LinAmd64/lib/libQt6Core.so.6 ./
cp -L /opt/QtDev/install_LinAmd64/lib/libQt6Network.so.6 ./
cp -L /usr/lib/x86_64-linux-gnu/libcrypto.so.3 ./

mkdir -p plugins-dist Plugins
cd plugins-dist
/opt/QtDev/install_LinAmd64/bin/qmake /APP/plugins-dist/CameronRecorder/CameronRecorder.pro -after "DESTDIR=/APP/build-Cameron/Plugins"
make -j10 VERBOSE=1

bash /APP/BUILD_DEB.sh
