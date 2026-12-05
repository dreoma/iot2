FROM ubuntu:24.04 AS build
RUN apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq \
    cmake g++ libc-ares-dev libbrotli-dev libmariadb-dev libmariadb-dev-compat libcurl4-openssl-dev libdrogon-dev libhiredis-dev libjsoncpp-dev libpq-dev libsqlite3-dev libssl-dev libyaml-cpp-dev uuid-dev zlib1g-dev
WORKDIR /app
COPY tests/CMakeLists.txt tests/telegram_mock.cpp tests/fixture_backend.cpp ./
RUN cmake -S . -B build -DIOT_BUILD_TEST_CLIENTS=OFF && cmake --build build --target telegram_mock -j2

FROM ubuntu:24.04
RUN apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq \
    curl libcurl4 libdrogon-dev && rm -rf /var/lib/apt/lists/*
COPY --from=build /app/build/telegram_mock /usr/local/bin/telegram_mock
CMD ["telegram_mock"]
