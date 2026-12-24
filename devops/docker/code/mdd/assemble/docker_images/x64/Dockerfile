FROM ubuntu:22.04
MAINTAINER OPSWAT Team <team@opswat.com>
LABEL Description="Ubuntu x64"

#This is a workaround due to ICAP blocking http://ubuntu.com breaking apt-get update
COPY ./sources.list /etc/apt/sources.list
#disable cert checking
COPY ./01-vendor-ubuntu /etc/apt/apt.conf.d/01-vendor-ubuntu

COPY ./setup_build_env.sh /opt
RUN adduser --disabled-password --gecos "" builder
RUN echo 'debconf debconf/frontend select Noninteractive' | debconf-set-selections

# FD-6708 | OPTEL (OpenTelemetry) builds. setup_build_env.sh bootstraps vcpkg into
# VCPKG_ROOT; scripts/Helper/build_linux.sh --optel reuses it to pull opentelemetry-cpp.
# Cap vcpkg's per-port parallelism for the opentelemetry-cpp/grpc compile. Higher =
# faster image build but more peak RAM; grpc cc1plus is memory-heavy and can OOM-kill
# if this is too high for the host. Drop back to 4 if the build dies with
# "Killed signal terminated program cc1plus".
ENV VCPKG_ROOT=/opt/vcpkg
ENV VCPKG_MAX_CONCURRENCY=8

RUN /opt/setup_build_env.sh

WORKDIR /opt
