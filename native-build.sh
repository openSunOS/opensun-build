#!/usr/bin/env bash
# Run illumos nightly in the OpenIndiana build VM.
#
#   ./native-build.sh [start] [--incremental]   preflight, push config, launch (detached in guest)
#   ./native-build.sh status                    is nightly running? last log lines
#   ./native-build.sh follow                    poll until nightly finishes, mirror logs to vm/
#   ./native-build.sh preflight                 prerequisite checks only
#
# nightly runs under nohup inside the guest, so a dropped SSH session or a host
# restart of this script never kills it. Re-running `start` while a build is
# active only attaches. Exit status lands in /code/illumos-gate/log/opensun.exit.
set -euo pipefail
cd "$(dirname "$0")"
ssh=scripts/vmssh
gate=/code/illumos-gate
log=vm/native-build.log
stamp() { date -u +%FT%TZ; }
say() { printf '%s %s\n' "$(stamp)" "$*" | tee -a "$log"; }

preflight() {
  $ssh '/bin/sh -c "set -e
    pkg list -H metapackages/build-essential install/distribution-constructor developer/illumos-closed
    test -d /opt/onbld/closed/root_i386 || { echo missing closed bins; exit 1; }
    test -x /usr/gcc/10/bin/gcc; test -x /usr/gcc/14/bin/gcc
    command -v git; test -f '$gate'/opensun.sh
    df -h /code | tail -1"' 2>&1 | tee -a "$log"
}

push_config() {
  # Replace the managed block idempotently; the upstream env template above it stays untouched.
  $ssh "f=$gate/opensun.sh; sed '/^# >>> OpenSun overrides/,/^# <<< OpenSun overrides/d' \$f > \$f.new &&
        cat >> \$f.new && mv \$f.new \$f && chown opensun \$f" < config/opensun-env.sh
  say "pushed config/opensun-env.sh"
}

apply_patches() {
  # OpenSun changes to the gate live in patches/gate/*.patch (git format), applied in
  # order as the build user. A patch that is already applied is skipped.
  local p
  for p in patches/gate/*.patch; do
    [[ -e $p ]] || continue
    $ssh "su opensun -c 'cd $gate && t=\$(mktemp) && cat > \$t && if git apply -R --check \$t 2>/dev/null; then echo already; else git apply \$t && echo applied; fi; rm -f \$t'" < "$p" |
      sed "s|^|$(basename "$p"): |" | tee -a "$log"
  done
}

active() { $ssh "pgrep -u opensun -f '[n]ightly opensun.sh' >/dev/null"; }

start() {
  local extra=""
  [[ "${1:-}" == --incremental ]] && extra=i
  if active; then say "nightly already running; attaching"; follow; return; fi
  preflight
  push_config
  apply_patches
  say "launching nightly (extra='$extra')"
  $ssh -n "rm -f $gate/log/opensun.exit; su - opensun -c 'cd $gate && mkdir -p log && OPENSUN_NIGHTLY_EXTRA=$extra nohup sh -c \"ksh93 usr/src/tools/scripts/nightly opensun.sh; echo \\\$? > log/opensun.exit\" > log/opensun-nohup.out 2>&1 < /dev/null &'"
  sleep 5
  if active; then say "nightly running"
  elif rc=$($ssh "cat $gate/log/opensun.exit 2>/dev/null") && [[ -n $rc ]]; then say "nightly already finished (exit $rc)"
  else say "nightly failed to start"; $ssh "cat $gate/log/opensun-nohup.out"; return 1
  fi
}

status() {
  if active; then echo "nightly: RUNNING"; else echo "nightly: not running"; fi
  $ssh "cat $gate/log/opensun.exit 2>/dev/null | sed 's/^/last exit: /'; tail -5 $gate/log/nightly.log 2>/dev/null; ls -t $gate/log/nightly.log* 2>/dev/null | head -1 >/dev/null; uptime"
}

follow() {
  while active; do
    $ssh "tail -1 $gate/log/nightly.log 2>/dev/null" | sed "s/^/$(stamp) /" >> "$log" || true
    sleep "${OPENSUN_POLL:-120}"
  done
  local rc; rc="$($ssh "cat $gate/log/opensun.exit 2>/dev/null || echo unknown")"
  say "nightly finished, exit=$rc"
  mkdir -p vm/nightly
  $ssh "cat $gate/log/latest/mail_msg" > vm/nightly/mail_msg 2>/dev/null || true
  $ssh "cat $gate/log/latest/nightly.log" > vm/nightly/nightly.log 2>/dev/null || true
  cat vm/nightly/mail_msg | tee -a "$log"
  [[ "$rc" == 0 ]]
}

case "${1:-start}" in
  start) shift || true; start "${1:-}" ;;
  --incremental) start --incremental ;;
  status) status ;;
  follow) follow ;;
  preflight) preflight ;;
  *) sed -n '2,12p' "$0"; exit 2 ;;
esac
