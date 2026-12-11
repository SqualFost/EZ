FROM debian:bookworm-slim

RUN apt-get update && apt-get install -y --no-install-recommends \
        gcc \
        libc6-dev \
        make \
        iproute2 \
        procps \
        util-linux \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app

COPY Makefile ./
COPY include/ ./include/
COPY src/ ./src/
COPY config/ ./config/
COPY docker/ ./docker/

RUN make clean && make

ENV ISY_NO_TERMINAL=1

CMD ["./bin/ServeurISY", "docker/serveur.conf"]
