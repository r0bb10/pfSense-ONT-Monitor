#!/bin/sh

set -eu

PORTNAME="pfSense-pkg-ont-monitor"
ABI="${ABI:-FreeBSD:15:amd64}"
PREFIX="/usr/local"
ROOT=$(cd -- "$(dirname -- "$0")" && pwd)
FILES="${ROOT}/files"
BUILD="${ROOT}/build"
STAGE="${BUILD}/stage"
OUTPUT="${BUILD}/pkg"

clean() {
	rm -rf "${STAGE}" "${OUTPUT}"
	rm -f "${BUILD}/+MANIFEST" "${BUILD}/plist"
}

validate_version() {
	case "${PORTVERSION:-}" in
		''|[!0-9]*|*[!0-9A-Za-z._+-]*)
			printf '%s\n' 'Set PORTVERSION to a package version without its v prefix.' >&2
			exit 2
			;;
	esac
}

json_escape() {
	awk '{ gsub(/\\/, "\\\\"); gsub(/\t/, "\\t"); gsub(/"/, "\\\""); printf "%s\\n", $0 }'
}

stage() {
	validate_version
	rm -rf "${STAGE}"
	mkdir -p "${STAGE}"
	sed "s|%%DATADIR%%|share/${PORTNAME}|g" "${ROOT}/pkg-plist" > "${BUILD}/plist"
	while IFS= read -r entry; do
		mode=0644
		case "${entry}" in
			/*) path="${entry}" ;;
			etc/rc.d/*) path="${PREFIX}/${entry}"; mode=0555 ;;
			*) path="${PREFIX}/${entry}" ;;
		esac
		mkdir -p "${STAGE}${path%/*}"
		install -m "${mode}" "${FILES}${path}" "${STAGE}${path}"
	done < "${BUILD}/plist"

	for file in \
		"${STAGE}${PREFIX}/pkg/ont-monitor.xml" \
		"${STAGE}${PREFIX}/share/${PORTNAME}/info.xml"; do
		sed "s/%%PKGVERSION%%/${PORTVERSION}/g" "${file}" > "${file}.tmp"
		mv "${file}.tmp" "${file}"
	done
}

manifest() {
	post_install_script=$(sed "s/%%PORTNAME%%/${PORTNAME}/g" "${FILES}/pkg-install.in" | json_escape)
	pre_deinstall_script=$(sed "s/%%PORTNAME%%/${PORTNAME}/g" "${FILES}/pkg-deinstall.in" | json_escape)

	cat > "${BUILD}/+MANIFEST" <<EOF
name: "${PORTNAME}"
version: "${PORTVERSION}"
origin: "net/${PORTNAME}"
comment: "ZTE F6005 ONT monitor for pfSense"
maintainer: "noreply@github.com"
prefix: "${PREFIX}"
abi: "${ABI}"
desc: "pfSense dashboard widget and status page for ZTE F6005 ONT device, GPON, and Ethernet metrics."
www: "https://github.com/r0bb10/pfSense-ONT-Monitor"
licenselogic: "single"
licenses: ["MIT"]
categories: ["net"]
scripts: {
  post-install: "${post_install_script}",
  pre-deinstall: "${pre_deinstall_script}"
}
EOF

}

package() {
	stage
	manifest
	mkdir -p "${OUTPUT}"
	pkg create -M "${BUILD}/+MANIFEST" -p "${BUILD}/plist" -r "${STAGE}" -o "${OUTPUT}"
	find "${OUTPUT}" -maxdepth 1 -type f -print
}

case "${1:-package}" in
	clean) clean ;;
	stage) stage ;;
	package) package ;;
	*) echo "Usage: $0 [package|stage|clean]" >&2; exit 2 ;;
esac
