# The try front. It serves pages, the API and discovery, and calls the runner
# only through contract C-R. It never compiles or runs a program itself.
#
# The build stage compiles the front and checks every example's recorded output
# against the release compiler, so a stale recording fails the build.
FROM ubuntu:24.04 AS build
RUN apt-get -o Acquire::Retries=5 update && apt-get -o Acquire::Retries=5 install -y --no-install-recommends ca-certificates curl git && rm -rf /var/lib/apt/lists/*
RUN curl -fsSL https://raw.githubusercontent.com/iyilang/iyi/v0.22.0/install.sh | IYI_VERSION=0.22.0 IYI_PREFIX=/opt/iyi sh
ENV PATH=/opt/iyi/bin:$PATH
WORKDIR /src
COPY . .
RUN iyi build try.iyi -o /front
RUN set -e; for slug in $(cut -d'|' -f1 content/examples/index.txt); do \
      iyi run --no-color content/examples/$slug.iyi > /tmp/$slug.out; \
      cmp /tmp/$slug.out content/examples/$slug.out; \
    done

FROM ubuntu:24.04
RUN apt-get -o Acquire::Retries=5 update && apt-get -o Acquire::Retries=5 install -y --no-install-recommends ca-certificates && rm -rf /var/lib/apt/lists/* && useradd --system --uid 10001 app
COPY --from=build /opt/iyi/share/iyi/SPEC.md /opt/iyi/share/iyi/SPEC.md
COPY --from=build /front /usr/local/bin/front
WORKDIR /app
COPY content /app/content
COPY openapi /app/openapi
COPY web /app/web
ENV PORT=8080 IYI_WEB_ENV=production SPEC_PATH=/opt/iyi/share/iyi/SPEC.md
USER 10001
ENTRYPOINT ["/usr/local/bin/front"]
