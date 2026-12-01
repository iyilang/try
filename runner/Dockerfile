# The try runner image: the iyi 0.22.0 toolchain plus the confinement helper
# and the root supervisor. Built from ubuntu:24.04 (glibc 2.39, above the
# tarball's 2.31 floor). The submission runs as uid 20001; the supervisor is root.

FROM ubuntu:24.04 AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends ca-certificates curl gcc libc6-dev \
 && rm -rf /var/lib/apt/lists/*

ARG IYI_VERSION=0.22.0
# The release tarball, checked against its sha256 pinned here (the value in the
# release's SHA256SUMS, measured on 2026-12-01). The installer fetched SHA256SUMS
# from the same release at build time and failed when that fetch failed.
ARG IYI_LINUX_SHA256=a6e5710e276b2b63b93591e1a6c6012d6df2a091898fc34ff3fdb99bb13d2038
RUN curl -fsSL --retry 5 -o /tmp/iyi.tgz \
      https://github.com/iyilang/iyi/releases/download/v${IYI_VERSION}/iyi-${IYI_VERSION}-linux-x86_64.tar.gz \
 && echo "${IYI_LINUX_SHA256}  /tmp/iyi.tgz" | sha256sum -c - \
 && mkdir -p /opt/iyi && tar -xzf /tmp/iyi.tgz -C /opt/iyi && rm /tmp/iyi.tgz

# Programs compile and run without the Crystal standard library and the daemon
# (measured on Linux x86_64 in ci/toolchain-probe.sh). Both are deleted.
RUN rm -rf /opt/iyi/share/iyi/crystal /opt/iyi/bin/iyi-daemon \
 && /opt/iyi/bin/iyi version | head -n 1 > /tmp/compiler.txt \
 && test -s /tmp/compiler.txt

RUN mkdir -p /src /out
COPY runner/sandbox/no-egress.c /src/no-egress.c
RUN gcc -static -O2 -Wall -Wextra -Werror -o /out/no-egress /src/no-egress.c

COPY runner/sandbox/extra-deny.c /src/extra-deny.c
RUN gcc -O2 -Wall -Wextra -Werror -o /out/extra-deny /src/extra-deny.c

COPY runner/exec/runner-exec.c /src/runner-exec.c
RUN gcc -O2 -Wall -Wextra -Werror -o /out/runner-exec /src/runner-exec.c

FROM ubuntu:24.04
# iyi links through cc, so the runtime needs gcc and libc6-dev. The selftest
# and the probe use sh, grep and id from the base image.
RUN apt-get update \
 && apt-get install -y --no-install-recommends gcc libc6-dev ca-certificates \
 && rm -rf /var/lib/apt/lists/* \
 && groupadd --gid 20001 submit \
 && useradd --uid 20001 --gid 20001 --no-create-home --shell /usr/sbin/nologin submit \
 && mkdir -p /opt/try /scratch \
 && chmod 0755 /scratch /tmp \
 && chmod 0755 /tmp

COPY --from=build /opt/iyi /opt/iyi
COPY --from=build /tmp/compiler.txt /opt/try/compiler.txt
COPY --from=build /out/no-egress /usr/local/bin/no-egress
COPY --from=build /out/extra-deny /usr/local/bin/extra-deny
COPY --from=build /out/runner-exec /usr/local/bin/runner-exec
ENV PATH=/opt/iyi/bin:/usr/local/bin:/usr/bin:/bin

EXPOSE 9292
ENTRYPOINT ["/usr/local/bin/runner-exec"]
