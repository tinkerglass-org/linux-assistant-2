# Used by `make container`: builds everything and hands out the files.
FROM debian:12-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
	gcc gcc-mingw-w64-i686 libc6-dev libusb-1.0-0-dev make pkg-config
COPY Makefile /work/
COPY src /work/src
COPY test /work/test
WORKDIR /work
RUN make

FROM scratch
COPY --from=build /work/build/ /
