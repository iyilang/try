# The try front. It serves pages, the API and discovery, and calls the runner
# only through contract C-R. It never compiles or runs a program itself.
#
# The build stage compiles the front and checks every example's recorded output
# against the release compiler, so a stale recording fails the build.
#
# apt runs as one retried unit (update and install together). A timed-out
# mirror leaves a partial index, and an install against it fails on a
# dependency; retrying only `update` does not repair that.
FROM ubuntu:24.04 AS build
RUN set -e; for i in 1 2 3 4 5; do \
      if apt-get update && apt-get install -y --no-install-recommends ca-certificates curl git; then break; fi; \
      echo "apt attempt $i failed; retrying"; sleep 20; \
    done; \
    command -v git >/dev/null; command -v curl >/dev/null; \
    rm -rf /var/lib/apt/lists/*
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
RUN set -e; for i in 1 2 3 4 5; do \
      if apt-get update && apt-get install -y --no-install-recommends ca-certificates; then break; fi; \
      echo "apt attempt $i failed; retrying"; sleep 20; \
    done; \
    rm -rf /var/lib/apt/lists/* && useradd --system --uid 10001 app
COPY --from=build /opt/iyi/share/iyi/SPEC.md /opt/iyi/share/iyi/SPEC.md
COPY --from=build /front /usr/local/bin/front
WORKDIR /app
COPY content /app/content
COPY openapi /app/openapi
COPY web /app/web
ENV PORT=8080 IYI_WEB_ENV=production SPEC_PATH=/opt/iyi/share/iyi/SPEC.md
USER 10001
ENTRYPOINT ["/usr/local/bin/front"]
