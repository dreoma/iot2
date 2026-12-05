FROM ubuntu:24.04
RUN apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq \
    cmake g++ libgtest-dev libcurl4-openssl-dev libssl-dev nlohmann-json3-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY common/crypto ./common/crypto
COPY iot-core/src ./iot-core/src
COPY tests/api ./tests/api
RUN cmake -S tests/api -B tests/api/build && cmake --build tests/api/build -j2
CMD ["ctest", "--test-dir", "tests/api/build", "--output-on-failure"]
