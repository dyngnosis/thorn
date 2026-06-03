FROM debian:bookworm-slim

RUN apt-get update && apt-get install -y --no-install-recommends \
        gcc \
        make \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app
COPY . .
RUN make

VOLUME ["/data"]
EXPOSE 4006 4007

CMD ["./thorn", "-p", "4006", "-m", "4007", "-s", "/data"]
