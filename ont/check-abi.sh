#!/bin/sh
set -eu
export LC_ALL=C

if [ "$#" -eq 0 ]; then
	printf 'Usage: %s <binary> [binary ...]\n' "$0" >&2
	exit 2
fi

for binary do
	headers=$(readelf -hlWV "$binary")
	printf '%s\n' "$headers" | awk -v file="$binary" '
		/Class:.*ELF32/ { arm32 = 1 }
		/Data:.*little endian/ { little = 1 }
		/Machine:.*ARM/ { arm = 1 }
		/Type:.*DYN/ { pie = 1 }
		/Flags:.*soft-float ABI/ { soft = 1 }
		/Requesting program interpreter: \/lib\/ld-linux\.so\.3\]/ { loader = 1 }
		/GNU_RELRO/ { relro = 1 }
		/GNU_STACK/ && $(NF - 1) == "RW" { nonexec_stack = 1 }
		/Name: GLIBC_/ {
			version = $0
			sub(/^.*Name: GLIBC_/, "", version)
			sub(/[[:space:]].*$/, "", version)
			split(version, parts, ".")
			if (parts[1] != 2 || parts[2] + 0 > 26 || (parts[2] == 26 && parts[3] + 0 > 0))
				incompatible = 1
		}
		END {
			if (!arm32 || !little || !arm || !soft || !loader || incompatible ||
			    !pie || !relro || !nonexec_stack) {
				print file ": unexpected ONT ABI, glibc requirement or ELF protections"
				exit 1
			}
		}'
done
