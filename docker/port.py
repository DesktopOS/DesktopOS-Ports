"""docker: Docker's command-line client, written in Go, which speaks to the engine in Linux. See README.md."""

import shutil

UPSTREAM = "external/docker-cli"
BUNDLE = "docker"

# A command for Terminal, which the launcher has no use for.
APPLICATION = None

# The engine, and the internet and the local network for signing in to Docker Hub in a browser and for engines
# elsewhere.
USES = ["machines.docker", "network:internet", "network:local"]

VERSION = "29.10.2"


def build(port):
    # Upstream keeps its module's requirements in vendor.mod and vendor.sum, which its scripts name go.mod and go.sum.
    for name in ("mod", "sum"):
        shutil.copyfile(port.source / f"vendor.{name}", port.source / f"go.{name}")
    # As upstream's scripts/build/binary builds a release: its version and commit in the program, without DWARF, and
    # without gRPC's tracing, which it does not use.
    revision = port.upstream_revision()[:7]
    port.go(
        {"docker": "./cmd/docker"},
        tags=["grpcnotrace"],
        ldflags=[
            "-w",
            f"-X github.com/docker/cli/cli/version.GitCommit={revision}",
            f"-X github.com/docker/cli/cli/version.Version={VERSION}",
        ],
    )
    port.stage(
        "docker",
        files={"Licenses/docker.txt": port.source / "LICENSE", "Licenses/NOTICE.txt": port.source / "NOTICE"},
    )
