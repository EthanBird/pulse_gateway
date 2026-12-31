#!/bin/sh
# Called after python build.py --core-only, in Alpine or on Apple Silicon.
set -eu
if [ "$(uname -s)" = Linux ]; then
    apk add --no-cache g++ make cmake openssl-dev openssl-libs-static nghttp2-dev nghttp2-static musl-dev linux-headers pkgconf
    ssl=/usr
    tls=/etc/ssl/certs/ca-certificates.crt
    link="-static -Wl,-z,stack-size=4194304 -s -lnghttp2"
    http2=ON
else
    ssl=$(brew --prefix openssl@3)
    tls=/etc/ssl/cert.pem
    link="-framework Security -framework CoreFoundation -framework SystemConfiguration"
    http2=OFF
fi
curl_dir=build/curl-8.24.0
tar xzf build/curl.tar.gz -C build
cmake -S "$curl_dir" -B "$curl_dir/release" -DCMAKE_BUILD_TYPE=Release \
    -DOPENSSL_ROOT_DIR="$ssl" -DCURL_USE_OPENSSL=ON -DCURL_USE_LIBPSL=OFF \
    -DCURL_USE_LIBSSH2=OFF -DCURL_USE_LIBSSH=OFF -DUSE_LIBIDN2=OFF -DCURL_DISABLE_LDAP=ON \
    -DCURL_DISABLE_WEBSOCKETS=OFF -DUSE_NGHTTP2=$http2 -DCURL_ZLIB=OFF \
    -DCURL_BROTLI=OFF -DCURL_ZSTD=OFF -DBUILD_SHARED_LIBS=OFF \
    -DBUILD_TESTING=OFF -DBUILD_CURL_EXE=OFF -DBUILD_EXAMPLES=OFF \
    -DBUILD_LIBCURL_DOCS=OFF -DBUILD_MISC_DOCS=OFF -DCURL_CA_BUNDLE="$tls" \
    -DCURL_CA_PATH=/etc/ssl/certs
cmake --build "$curl_dir/release" --parallel 3
civet=build/civetweb-1.16
cc -O2 -DUSE_WEBSOCKET -DNO_SSL -DNO_CGI -DNO_FILES -DNO_CACHING -DUSE_IPV6 \
    -DUSE_STACK_SIZE=4194304 -I"$civet/include" -c "$civet/src/pulse_civet.c" -o build/civet.o
c++ -O2 -std=c++17 -pthread -Ibuild -I"$civet/include" -I"$curl_dir/include" \
    -I"$ssl/include" -c native/host.cpp -o build/pulse-host.o
c++ -o build/pulse build/pulse-host.o build/civet.o build/gateway.a \
    "$curl_dir/release/lib/libcurl.a" "$ssl/lib/libssl.a" "$ssl/lib/libcrypto.a" \
    $link -lm -ldl -pthread
if [ "$(uname -s)" = Darwin ]; then
    otool -L build/pulse
    if otool -L build/pulse | grep -E '/opt/homebrew|/usr/local|@rpath'; then exit 1; fi
    codesign --force --sign - build/pulse
fi
