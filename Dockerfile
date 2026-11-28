# Многостадийная сборка Linux; компиляция выполняется на ПК, не на роутере.
# Автор: Мизикин Владислав. Дата: 28.11.2026.
FROM debian:trixie-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates g++ cmake ninja-build pkg-config libboost-json1.83-dev \
    libsqlite3-dev libssl-dev libcurl4-openssl-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt ./
COPY src/ src/
COPY tests/ tests/
RUN cmake -S . -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
    && cmake --build /build -j2
RUN --network=none ctest --test-dir /build --output-on-failure

FROM debian:trixie-slim AS runtime
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates openssl passwd libstdc++6 libsqlite3-0 libssl3t64 libcurl4t64 \
    && rm -rf /var/lib/apt/lists/* \
    && groupadd --gid 10001 jkbot \
    && useradd --uid 10001 --gid 10001 --no-create-home --shell /usr/sbin/nologin jkbot \
    && mkdir /config /data \
    && chown 10001:10001 /data
COPY --from=build /build/jk_bot /usr/local/bin/jk_bot
USER 10001:10001
WORKDIR /data
# Указание прокси обязательно для сетевых режимов. Не объявляем VOLUME: Xiaomi проверяет метаданные.
ENTRYPOINT ["/usr/local/bin/jk_bot", "--config", "/config/config.json", "--require-socks5"]
