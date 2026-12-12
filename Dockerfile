# @brief Образ для сборки Cameron
#
# Собрать образ контейнера: sudo docker build --no-cache -t cameron .
# Запустить контейнер (и сборку содержимого): sudo docker run --mount type=bind,source=`pwd`/.,target=/APP --rm -e SOURCE_DATE_EPOCH=1662635002 -t cameron:latest  #--Вместо pwd подставить $WORKSPACE для сборки на Jenkins
# Войти в шелл не запущенного контейнера: sudo docker run -it --entrypoint /bin/bash --mount type=bind,source=`pwd`/.,target=/APP cameron
# Войти в шелл запущенного контейнера: sudo docker exec -it cameron /bin/bash
# docker run --rm --mount "type=bind,source=$($PWD.Path),target=/APP" cameron
#
# Get install folder from image to host
# id=$(sudo docker create licensingserver:latest)
# sudo docker cp $id:/opt/Qt/Qt630/install_LinAmd64 /opt/Qt/Qt630/
# sudo docker rm -v $id
#
# @author 2me@pavelk.ru

FROM ubuntu:20.04
LABEL maintainer="2me@pavelk.ru"

ARG QT_VERSION=6.12.1
ARG BUILD_JOBS=4
ENV DEBIAN_FRONTEND=noninteractive

# RUN
RUN apt-get update && apt-get install -y --no-install-recommends build-essential ca-certificates git ninja-build perl pkg-config software-properties-common wget \
    && add-apt-repository -y ppa:ubuntu-toolchain-r/test \
    && apt-get update \
    && apt-get install -y --no-install-recommends gcc-13 g++-13 \
    && update-alternatives --install /usr/bin/gcc gcc /usr/bin/gcc-13 100 \
    && update-alternatives --install /usr/bin/g++ g++ /usr/bin/g++-13 100 \
    && rm -rf /var/lib/apt/lists/*

# CMake
# The amd64 CMake binary supports glibc 2.31.
RUN wget -4 --tries=5 --timeout=60 --retry-connrefused --waitretry=3 "https://github.com/Kitware/CMake/releases/download/v3.30.5/cmake-3.30.5-linux-x86_64.tar.gz" -O /tmp/cmake.tar.gz \
    && tar -xf /tmp/cmake.tar.gz -C /usr/local --strip-components=1 \
    && rm /tmp/cmake.tar.gz

# OpenSSL
RUN wget -4 --tries=5 --timeout=60 --retry-connrefused --waitretry=3 "https://github.com/openssl/openssl/releases/download/openssl-3.0.18/openssl-3.0.18.tar.gz" -O /tmp/openssl.tar.gz \
    && tar -xf /tmp/openssl.tar.gz -C /tmp \
    && cd "/tmp/openssl-3.0.18" \
    && ./config --prefix=/opt/openssl --libdir=lib shared no-tests \
    && make -j"${BUILD_JOBS}" && make install_sw \
    && echo /opt/openssl/lib > /etc/ld.so.conf.d/cameron-openssl.conf \
    && ldconfig \
    && rm -rf /tmp/openssl*

# Qt Dev
# Исторические заметки для полной сборки Qt (текущая сборка использует только qtbase):
#--module-subset=qtbase,qtdeclarative,qtquickcontrols,qtquickcontrols2,qtgraphicaleffects,qtshadertools,qtsvg
# Qt build bugfixes https://bugreports.qt.io/browse/QTBUG-124209
# Only Qt Core and Network are needed, including their private headers and qmake.
RUN git clone --branch "v${QT_VERSION}" --depth 1 https://github.com/qt/qtbase.git /opt/QtDev/src \
    && cmake -S /opt/QtDev/src -B /opt/QtDev/build_LinAmd64 -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/opt/QtDev/install_LinAmd64 \
        -DOPENSSL_ROOT_DIR=/opt/openssl \
        -DBUILD_SHARED_LIBS=ON \
        -DQT_BUILD_EXAMPLES=OFF \
        -DQT_BUILD_TESTS=OFF \
        -DFEATURE_gui=OFF -DFEATURE_widgets=OFF -DFEATURE_glib=OFF -DFEATURE_icu=OFF -DFEATURE_dbus=OFF -DFEATURE_system_zlib=OFF -DFEATURE_system_pcre2=OFF -DFEATURE_zstd=OFF -DFEATURE_openssl_linked=ON \
    && cmake --build /opt/QtDev/build_LinAmd64 --parallel "${BUILD_JOBS}" \
    && cmake --install /opt/QtDev/build_LinAmd64 \
    && rm -rf /opt/QtDev/src /opt/QtDev/build_LinAmd64

# Build App
WORKDIR /APP
CMD ["bash", "/APP/BUILD_APP.sh"]
