# Qt6 core unit suite; production image serves landing/ through Nginx.
FROM debian:trixie-slim@sha256:a72b4433de1cf7d6bae0c4cee74d0547f58601a643b3375f070c51600d63b6b2 AS test
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential cmake ninja-build qt6-base-dev zlib1g-dev && rm -rf /var/lib/apt/lists/*
ENV LANG=C.UTF-8 \
    CMAKE_BUILD_PARALLEL_LEVEL=2
WORKDIR /src
COPY VERSION /src/VERSION
COPY desktop/core /src/desktop/core
RUN cmake -S desktop/core -B /build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DLIBFURRY_CORE_TESTS=ON \
        -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG --param ggc-min-expand=20 --param ggc-min-heapsize=65536" \
        -DCMAKE_EXE_LINKER_FLAGS="-Wl,--no-keep-memory -Wl,--reduce-memory-overheads" \
    && nice -n 19 cmake --build /build --parallel 2 -- -l 2
RUN --network=none mkdir /report && \
    /build/libfurry_core_tests -o /report/junit.xml,junitxml -o -,txt

FROM scratch AS test-report
COPY --from=test /report /

FROM nginx:1.31.9-alpine@sha256:fb4658584bd9a916ffb6f6e365f97c25cfdb2923801f551ea08356e695f14ff7
COPY nginx.conf /etc/nginx/conf.d/default.conf
COPY landing/ /usr/share/nginx/html/
EXPOSE 80
HEALTHCHECK --interval=15s --timeout=3s --start-period=5s --retries=3 CMD wget -q --spider http://127.0.0.1/ || exit 1
