# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# The coverage container of scripts/coverage-container.sh, prebuilt. Build from
# the repository root with only the files it copies as the context:
#   tar -c scripts/install-cpu-deps.sh scripts/install-amd-build-deps.sh tools/coverage |
#       docker build -f tools/coverage/Dockerfile -t mainstream-cov:local -
FROM rocm/dev-ubuntu-24.04:7.2
COPY scripts/install-cpu-deps.sh scripts/install-amd-build-deps.sh /deps/scripts/
COPY tools/coverage/install-coverage-deps.sh tools/coverage/coverage-entrypoint.sh /deps/coverage/
RUN cd /deps && sh scripts/install-cpu-deps.sh && sh scripts/install-amd-build-deps.sh \
 && sh coverage/install-coverage-deps.sh && rm -rf /var/lib/apt/lists/*
ENV PYTHONDONTWRITEBYTECODE=1 PATH=/opt/rocm/bin:$PATH
ENTRYPOINT ["sh", "/deps/coverage/coverage-entrypoint.sh"]
