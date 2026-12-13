# docker

This port builds [Docker CLI 29.10.2](../external/docker-cli), Docker's command-line client written
in Go, as the `docker` bundle for aarch64 and x86_64, with the SDK's `desktop-go` and cgo (see
[Go ports](../README.md#go-ports)). It speaks to the Docker engine that DesktopOS runs in Linux,
through `/dev/docker`
([services/machines.md](https://github.com/desktopos/DesktopOS/blob/master/services/machines.md#docker)),
so it needs the [linux](../linux/README.md) bundle installed too.

## Building and installing

```sh
./ports.py build docker --arch all
```

stages `out/<arch>/docker`:

```
docker/docker                  the program
docker/Manifest.json           what it uses
docker/Licenses/docker.txt     upstream's LICENSE
docker/Licenses/NOTICE.txt     upstream's NOTICE
```

For a QEMU run, with the machine stopped, `./ports.py install docker` puts it in the production
build's data volume as `/User/Apps/docker`. In Terminal it is `docker`, on the path as
[every installed bundle is](../README.md#installing):

```sh
docker run -p 8080:80 -v "$PWD":/usr/share/nginx/html nginx
```

serves the folder Terminal is in at `http://localhost:8080`, once the person allows Linux to use it.

## How it is ported

- Upstream keeps its module's requirements in `vendor.mod` and `vendor.sum`, which the recipe copies
  to `go.mod` and `go.sum` before vendoring, as upstream's scripts do. Its modules come from them,
  with the SDK's `golang.org/x/sys` in place of the release it locks, and the patches in
  [modules](../modules) for `github.com/sirupsen/logrus`, which tells a terminal as on Linux,
  `github.com/moby/sys/user`, which reads `/etc/passwd` and `/etc/group` as on other Unix systems,
  and `github.com/moby/sys/signal`, which names DesktopOS's signals, numbered as Linux's are, so
  `docker run` passes on the signals it is sent, such as Ctrl-C's, to the container.
- It is built as upstream's `scripts/build/binary` builds a release: with its version and commit in
  the program, without DWARF, and with the `grpcnotrace` tag.
- [patches](patches): the default host is `unix:///dev/docker`. `DOCKER_HOST`, `-H` and contexts
  name others as usual.
- Its manifest declares `machines.docker`, and `network:internet` and `network:local` for signing in
  to Docker Hub in a browser and for engines elsewhere. Run from Terminal, it has them as Terminal's
  shell does. Pulling images is the engine's, in Linux.

## What doesn't work

- No CLI plugins are built, so neither `docker compose` nor `docker buildx`.
- `docker swarm unlock` cannot read the key from a terminal: `golang.org/x/term` has no DesktopOS
  patch for the release the CLI locks.
- Real-time signals are not passed on to a container.
- Only images of the computer's architecture run
  ([limitations](https://github.com/desktopos/DesktopOS/blob/master/services/machines.md#limitations)).
