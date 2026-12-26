#!/usr/bin/env bash
# Derive the OpenSun text-installer DC manifest from the upstream OpenIndiana
# template: OpenSun publisher first (its illumos packages win), OpenIndiana as
# the userland publisher, OpenSun identity and the OpenSun finalizer step.
set -euo pipefail
cd "$(dirname "$0")"
depot="${OPENSUN_DEPOT:-http://127.0.0.1:10000}"
# Installed systems fetch opensun packages from the static repo on GitHub Pages
# (openSunOS/pkg-repo, made by scripts/pkgsite).
post="${OPENSUN_POST_INSTALL_URL:-https://opensunos.github.io/pkg-repo/}"
awk -v depot="$depot" -v post="$post" '
  /<distribution name=/ { sub(/name="[^"]*"/, "name=\"OpenSun_2026.1_x86\"") }
  /<build_area>/ { sub(/>[^<]*</, ">rpool/distro_const/opensun-text<") }
  /<pkg_repo_default_authority>/ { sect="pre_main" }
  /<pkg_repo_addl_authority>/ { sect="pre_addl" }
  /<post_install_repo_default_authority>/ { sect="post_main" }
  /<post_install_repo_addl_authority>/ { sect="post_addl" }
  /url="/ && sect != "" {
    if (sect == "pre_main")  { u = depot;  a = "opensun" }
    if (sect == "pre_addl")  { u = "http://pkg.openindiana.org/hipster"; a = "openindiana.org" }
    if (sect == "post_main") { u = post; a = "opensun" }
    if (sect == "post_addl") { u = "http://pkg.openindiana.org/hipster"; a = "openindiana.org" }
    sub(/url="[^"]*"/, "url=\"" u "\"")
    pending = a
  }
  /authname="/ && pending != "" { sub(/authname="[^"]*"/, "authname=\"" pending "\""); pending = ""; sect = "" }
  /<pkg name="pkg:\/entire"\/>/ { print; print "\t\t\t<pkg name=\"pkg:/release/name\"/>"; next }
  # open-vm-tools only works on VMware and sits in maintenance everywhere else.
  /<pkg name="pkg:\/system\/virtualization\/open-vm-tools"\/>/ { next }
  /<script name="\/usr\/share\/distro_const\/boot_archive_archive.py">/ {
    print "\t\t\t\t<script name=\"/usr/share/distro_const/opensun_ba\">"
    print "\t\t\t\t\t<checkpoint"
    print "\t\t\t\t\t\tname=\"opensun-ba\""
    print "\t\t\t\t\t\tmessage=\"OpenSun boot archive identity\"/>"
    print "\t\t\t\t</script>"
  }
  /name="\/usr\/share\/distro_const\/post_boot_archive_pkg_image_mod">/ {
    print "\t\t\t\t<script name=\"/usr/share/distro_const/opensun_brand\">"
    print "\t\t\t\t\t<checkpoint"
    print "\t\t\t\t\t\tname=\"opensun-brand\""
    print "\t\t\t\t\t\tmessage=\"OpenSun identity\"/>"
    print "\t\t\t\t</script>"
  }
  { print }
' upstream-text_mode_x86.xml > opensun_text_x86.xml
# Second pass: the upstream template ships both *_addl_authority blocks commented
# out; enable them (OpenSun needs OpenIndiana userland).
awk '{ l[NR] = $0 }
  END {
    for (i = 1; i <= NR; i++) if (l[i] ~ /<(pkg_repo|post_install_repo)_addl_authority>/ && l[i-1] ~ /Uncomment/ && l[i-2] ~ /<!--/) {
      drop[i-1] = drop[i-2] = 1
      for (j = i; j <= NR; j++) {
        if (l[j] ~ /<mirror url="" *\/>/) drop[j] = 1
        if (l[j] ~ /<\/(pkg_repo|post_install_repo)_addl_authority>/) { if (l[j+1] ~ /-->/) drop[j+1] = 1; break }
      }
    }
    for (i = 1; i <= NR; i++) if (!drop[i]) print l[i]
  }' opensun_text_x86.xml > opensun_text_x86.xml.tmp && mv opensun_text_x86.xml.tmp opensun_text_x86.xml
xmllint --noout opensun_text_x86.xml
echo "wrote dc/opensun_text_x86.xml"
