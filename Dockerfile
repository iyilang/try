# The try front. It serves pages, the API and discovery, and calls the runner
# only through contract C-R. It never compiles or runs a program itself.
#
# The build stage compiles the front and checks every example's recorded output
# against the release compiler, so a stale recording fails the build.
#
# No apt runs in this build. The archive.ubuntu.com mirror was unreachable from
# the CI runner for whole runs, so the build stage starts from the official
# buildpack-deps image, which already carries curl, git and CA certificates. The
# runtime stage takes the CA bundle from that same image.
# TZ is set because iyi's module installer calls Time.local, which rejects the
# zone name "/UTC" that this base image resolves to (iyi 0.22.0 bug, reported separately).
FROM buildpack-deps:noble AS build
ENV TZ=Etc/UTC
# bash, not sh: the installer wrapper needs pipefail, so a failed download fails the build.
COPY tools/install-iyi.sh /tmp/install-iyi.sh
RUN IYI_PREFIX=/opt/iyi bash /tmp/install-iyi.sh
ENV PATH=/opt/iyi/bin:$PATH
WORKDIR /src
COPY . .
RUN iyi build try.iyi -o /front
RUN set -e; for slug in $(cut -d'|' -f1 content/examples/index.txt); do \
      iyi run --no-color content/examples/$slug.iyi > /tmp/$slug.out; \
      cmp /tmp/$slug.out content/examples/$slug.out; \
    done

FROM ubuntu:24.04
COPY --from=build /etc/ssl/certs /etc/ssl/certs
RUN useradd --system --uid 10001 app
COPY --from=build /opt/iyi/share/iyi/SPEC.md /opt/iyi/share/iyi/SPEC.md
COPY --from=build /front /usr/local/bin/front
WORKDIR /app
COPY content /app/content
COPY openapi /app/openapi
COPY web /app/web
ENV PORT=8080 IYI_WEB_ENV=production SPEC_PATH=/opt/iyi/share/iyi/SPEC.md
USER 10001
ENTRYPOINT ["/usr/local/bin/front"]
