# >>> OpenSun overrides (managed by native-build.sh; edit config/opensun-env.sh on the host)
# Release build: non-DEBUG only (no D/F), cstyle, ABI check, packages, runtime checks, in-gate tools.
# OPENSUN_NIGHTLY_EXTRA lets the runner add -i for incremental rebuilds.
export NIGHTLY_OPTIONS="-nCAprt${OPENSUN_NIGHTLY_EXTRA:-}"
# Shadow compilation (gcc14 + smatch) roughly triples compile time; disabled for
# release images. Re-enable for code-quality runs by exporting OPENSUN_SHADOW=1.
if [[ "${OPENSUN_SHADOW:-0}" != 1 ]]; then
	export SHADOW_CCS= SHADOW_CCCS= ENABLE_SMATCH=
fi
# Parallelism sized for the 8 vCPU / 10 GiB build VM (host RAM limits apply).
export DMAKE_MAX_JOBS="${OPENSUN_JOBS:-8}"
# OpenSun distribution identity for generated IPS packages.
export PKGPUBLISHER_REDIST=opensun
export PKGVERS_BRANCH="${OPENSUN_PKGVERS:-2026.1.0.0}"
# Release string for /etc/motd (patches/gate/0001-opensun-motd.patch).
export OPENSUN_RELEASE="${OPENSUN_RELEASE_NAME:-OpenSun 2026.1}"
# Kernel/uname -v version: illumos-<gate commit>, as OpenIndiana does. Set here so
# the uncommitted OpenSun patches do not turn it into "...-dirty".
export VERSION="illumos-$(git -C "${CODEMGR_WS:-/code/illumos-gate}" rev-parse --short=10 HEAD)"
# Language runtimes as shipped by the OpenIndiana userland we build against
# (matches OI's own gate packages: perl-542 sun-solaris, python solaris-39/-314).
export PERL_VERSION=5.42 PERL_PKGVERS=-542 PERL_VARIANT=-thread-multi
export BUILDPERL32='#'
export PYTHON3_VERSION=3.9 PYTHON3_PKGVERS=-39 PYTHON3_SUFFIX=
export BUILDPY3b= PYTHON3b_VERSION=3.14 PYTHON3b_PKGVERS=-314 PYTHON3b_SUFFIX=
export ON_CLOSED_BINS=/opt/onbld/closed
unset ENABLE_SMB_PRINTING
# <<< OpenSun overrides
