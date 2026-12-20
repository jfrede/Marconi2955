# The browser front panel of the new firmware: one static program in an otherwise empty image.
# Build from the repository root:  docker build -f docker/Dockerfile -t marconi2955-panel .
# Add --build-arg FIRMWARE_VERSION="1.0.$(git rev-list --count HEAD)-$(git rev-parse --short=7 HEAD)" to show the
# version on the HELP page.
# The build only sees what .dockerignore lets through, so no ROM and no EEPROM data.

FROM alpine:3.25 AS build
RUN apk add --no-cache build-base
WORKDIR /src
# Shown on the HELP page; the build cannot ask git.
ARG FIRMWARE_VERSION=1.0
ENV FIRMWARE_VERSION=$FIRMWARE_VERSION
COPY emu/ emu/
COPY fw/ fw/
RUN mkdir /state && make -C fw panel PANEL_PAGE=/panel.html \
        CFLAGS="-O2 -std=c11 -Wall -Wextra -D_FORTIFY_SOURCE=2 -fstack-protector-strong -fPIE" \
        LDFLAGS="-static-pie -s"

FROM scratch
COPY --from=build /src/fw/build/panel /panel
COPY --from=build /src/fw/host/panel.html /panel.html
# EEPROM and NOVRAM of the instruments, kept in a volume; see compose.yaml.
COPY --from=build --chown=65534:65534 /state /state
USER 65534:65534
EXPOSE 2955
ENTRYPOINT ["/panel", "--listen", "0.0.0.0", "--port", "2955"]
CMD ["--sessions", "8", "--idle", "600", "--state", "/state"]
