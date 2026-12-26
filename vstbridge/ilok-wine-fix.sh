#!/usr/bin/env bash
#
# Let iLok's installer (PACE License Support, LicenseSupport.exe) run under Wine.
#
#   bash ilok-wine-fix.sh apply     patch the Wine prefix, or update the patches after a Wine upgrade
#   bash ilok-wine-fix.sh undo      restore Wine's own files and settings
#   bash ilok-wine-fix.sh status    show what is patched
#
# vstbridge's installer and uninstaller also use:
#
#   bash ilok-wine-fix.sh state     print one word: noprefix, none, current or outdated
#   bash ilok-wine-fix.sh ask-undo  offer to undo the patches; fails if they are still there after
#
# It uses ~/.wine, or the prefix in WINEPREFIX. Set WINE to use another wine command.
# It needs bash, Wine and the usual command line tools (od, dd, mktemp, cmp, timeout). It doesn't
# depend on the distribution or its init system.
#
# Nothing is downloaded or bundled: it patches copies of the installed Wine's own files.
# Wine's installed files (/usr/lib/wine or similar) are not touched.
#
# What it changes:
#
# 1. msiexec.exe and rundll32.exe (64- and 32-bit): sets the "OS version" in the file header to
#    10.0. Wine reports an older Windows to programs that don't declare Windows 10 support, and
#    the installer's version check runs inside these two programs.
#
# 2. sechost.dll (32-bit): wraps QueryServiceConfig2W. Wine can't report a service's failure
#    actions and fails with ERROR_INVALID_LEVEL, which makes the installer give up. The wrapper
#    calls Wine's function first, and only for that error answers "none set", as Windows does for
#    a service without failure actions. Only msiexec.exe is told to use this copy.
#
# Each patched copy also loses Wine's "builtin" marker, and gets a DllOverrides entry, so that
# Wine loads it instead of its own.
#
# Wine doesn't update patched files when it is upgraded, so they are always made from the files of
# the Wine that is installed now, and "state" compares them with those.
#
# An earlier version of this fix also replaced the 64-bit sechost.dll, and set the sechost override
# for every program. Applying and undoing both clean that up.

files='system32/msiexec.exe system32/rundll32.exe syswow64/msiexec.exe syswow64/rundll32.exe
       syswow64/sechost.dll'
old_files='system32/sechost.dll'                       # from the earlier version
overrides='HKCU\Software\Wine\DllOverrides'
msiexec_overrides='HKCU\Software\Wine\AppDefaults\msiexec.exe\DllOverrides'
marker=57696e65206275696c74696e20444c4c                  # "Wine builtin DLL"
function_name=517565727953657276696365436f6e666967325700 # "QueryServiceConfig2W", zero-ended

die() { printf '%s\n' "$*" >&2; exit 1; }

# Reading and writing binary files

hex() { od -An -v -tx1 -j"$2" -N"$3" "$1" | tr -d ' \n'; }                       # file offset size
u16() { od -An -v -tu2 -j"$2" -N2 "$1" | tr -d ' \n'; }                          # file offset
u32() { od -An -v -tu4 -j"$2" -N4 "$1" | tr -d ' \n'; }                          # file offset
size() { wc -c < "$1" | tr -d ' '; }

le32() {
	local v=$(( $1 & 0xffffffff ))
	printf '%02x%02x%02x%02x' $((v & 255)) $((v >> 8 & 255)) $((v >> 16 & 255)) $((v >> 24))
}

put() {  # file offset hex
	local text='' i
	for ((i = 0; i < ${#3}; i += 2)); do text+="\\x${3:i:2}"; done
	printf "$text" | dd of="$1" bs=1 seek="$2" conv=notrunc 2> /dev/null ||
		die "Can't write to $1"
}

is_builtin() { [ -f "$1" ] && [ "$(hex "$1" 64 16)" = "$marker" ]; }
# Our copies have zeros there, where Microsoft's files have code
is_patched() { [ -f "$1" ] && [ "$(hex "$1" 64 16)" = 00000000000000000000000000000000 ]; }
exists() { [ -e "$1" ] || [ -L "$1" ]; }
align() { echo $(( ($1 + $2 - 1) / $2 * $2 )); }

# Patches. Each works on a copy.

read_header() {  # sets pe
	[ "$(hex "$1" 0 2)" = 4d5a ] || die "$1 is not a Windows program file"
	pe=$(u32 "$1" 60)
	[ "$(hex "$1" "$pe" 4)" = 50450000 ] || die "$1 is not a Windows program file"
}

patch_os_version() {
	read_header "$1"
	put "$1" $((pe + 64)) 0a000000  # the same offset in 32- and 64-bit files
}

file_offset() {  # address in memory; sets offset
	local i length
	for ((i = 0; i < count; i++)); do
		length=${virtual_size[i]}
		((length > raw_size[i])) && length=${raw_size[i]}
		if (($1 >= address[i] && $1 < address[i] + length)); then
			offset=$((raw[i] + $1 - address[i]))
			return
		fi
	done
	die "address $1 is not in the file"
}

# i386 code for QueryServiceConfig2W(service, level, buffer, size, ret_size).
# Arguments: its address, the address of Wine's function. Sets code.
wrapper_code() {
	local o=$2 a=$1
	code=8b442408                            # mov eax, [esp+8]          level
	code+=83f802                             # cmp eax, 2                FAILURE_ACTIONS
	code+=740a                               # je wrap
	code+=83f804                             # cmp eax, 4                FAILURE_ACTIONS_FLAG
	code+=7405                               # je wrap
	code+=e9$(le32 $((o - a - 0x13)))        # jmp original
	code+=5589e55357                         # wrap: push ebp; mov ebp, esp; push ebx; push edi
	code+=83ec08                             # sub esp, 8
	code+=ff7518ff7514ff7510ff750cff7508     # push the five arguments
	code+=e8$(le32 $((o - a - 0x2f)))        # call original
	code+=85c0                               # test eax, eax             a newer Wine supports it
	code+=755f                               # jne done
	code+=64833d340000007c                   # cmp dword fs:[0x34], 124  ERROR_INVALID_LEVEL
	code+=7555                               # jne done
	code+=8d45ec50                           # push &needed
	code+=6a04                               # push 4
	code+=8d45f050                           # push &preshutdown
	code+=6a07                               # push 7                    PRESHUTDOWN_INFO
	code+=ff7508                             # push service
	code+=e8$(le32 $((o - a - 0x51)))        # call original             checks the handle
	code+=85c0                               # test eax, eax
	code+=743d                               # je done
	code+=bb14000000                         # mov ebx, 20               SERVICE_FAILURE_ACTIONSW
	code+=837d0c02                           # cmp dword [ebp+12], 2
	code+=7405                               # je sized
	code+=bb04000000                         # mov ebx, 4                ..._ACTIONS_FLAG
	code+=b9e7010000                         # sized: mov ecx, 487       ERROR_INVALID_ADDRESS
	code+=8b551885d2                         # mov edx, [ebp+24]; test edx, edx
	code+=7418                               # je fail
	code+=891a                               # mov [edx], ebx
	code+=b97a000000                         # mov ecx, 122              INSUFFICIENT_BUFFER
	code+=395d14                             # cmp [ebp+20], ebx
	code+=720c                               # jb fail
	code+=8b7d1089d931c0f3aa                 # clear the buffer
	code+=40                                 # inc eax
	code+=eb09                               # jmp done
	code+=64890d34000000                     # fail: mov fs:[0x34], ecx
	code+=31c0                               # xor eax, eax
	code+=8d65f85f5b5d                       # done: restore the registers
	code+=c21400                             # ret 20
}

patch_sechost() {
	local f=$1 optional table section_align file_align i s end=0 last
	local exports_rva exports_size exports functions names ordinals total name_rvas entry=''
	local original header rva length padded start

	read_header "$f"
	[ "$(u16 "$f" $((pe + 4)))" = 332 ] || die "$f is not a 32-bit file"
	count=$(u16 "$f" $((pe + 6)))
	optional=$((pe + 24))
	table=$((optional + $(u16 "$f" $((pe + 20)))))
	section_align=$(u32 "$f" $((optional + 32)))
	file_align=$(u32 "$f" $((optional + 36)))
	virtual_size=() address=() raw_size=() raw=()
	for ((i = 0; i < count; i++)); do
		s=($(od -An -v -tu4 -j$((table + 40 * i + 8)) -N16 "$f"))
		virtual_size[i]=${s[0]} address[i]=${s[1]} raw_size[i]=${s[2]} raw[i]=${s[3]}
		last=$((s[1] + (s[0] > s[2] ? s[0] : s[2])))
		((last > end)) && end=$last
	done

	# Find the function in the export table
	exports_rva=$(u32 "$f" $((optional + 96)))
	exports_size=$(u32 "$f" $((optional + 100)))
	file_offset "$exports_rva"; exports=$offset
	file_offset "$(u32 "$f" $((exports + 28)))"; functions=$offset
	file_offset "$(u32 "$f" $((exports + 32)))"; names=$offset
	file_offset "$(u32 "$f" $((exports + 36)))"; ordinals=$offset
	total=$(u32 "$f" $((exports + 24)))
	name_rvas=($(od -An -v -tu4 -j"$names" -N$((4 * total)) "$f"))
	for ((i = 0; i < total; i++)); do
		file_offset "${name_rvas[i]}"
		if [ "$(hex "$f" "$offset" 21)" = "$function_name" ]; then
			entry=$((functions + 4 * $(u16 "$f" $((ordinals + 2 * i)))))
			break
		fi
	done
	[ -n "$entry" ] || die "QueryServiceConfig2W not found in $f"
	original=$(u32 "$f" "$entry")
	((original >= exports_rva && original < exports_rva + exports_size)) &&
		die "QueryServiceConfig2W is forwarded to another file in $f"

	# Add the wrapper as a new section, and point the export table to it
	header=$((table + 40 * count))
	((header + 40 <= $(u32 "$f" $((optional + 60))))) &&
		[ -z "$(hex "$f" "$header" 40 | tr -d 0)" ] || die "no room for another section in $f"
	rva=$(align "$end" "$section_align")
	wrapper_code "$rva" "$original"
	length=$((${#code} / 2))
	padded=$(align "$length" "$file_align")
	start=$(align "$(size "$f")" "$file_align")
	dd if=/dev/zero of="$f" bs=1 count=0 seek=$((start + padded)) 2> /dev/null ||
		die "Can't write to $f"
	put "$f" "$start" "$code"
	# name (.ilokfix), sizes and offsets; flags: code, executable, readable
	put "$f" "$header" "2e696c6f6b666978$(le32 "$length")$(le32 "$rva")$(le32 "$padded")$(
		le32 "$start")00000000000000000000000020000060"
	put "$f" $((pe + 6)) "$(le32 $((count + 1)) | cut -c1-4)"
	put "$f" $((optional + 56)) "$(le32 "$(align $((rva + length)) "$section_align")")"
	put "$f" "$entry" "$(le32 "$rva")"
}

patch_file() {
	case $1 in
	*sechost.dll) patch_sechost "$1" ;;
	*) patch_os_version "$1" ;;
	esac
	put "$1" 64 00000000000000000000000000000000
}

# Wine

run_wine() { WINEPREFIX=$prefix WINEDEBUG=${WINEDEBUG--all} "$wine" "$@" 2> /dev/null < /dev/null; }
have_wine() { command -v "$wine" > /dev/null; }

need_wine() {
	have_wine || die "'$wine' was not found."
	run_wine reg query 'HKCU\Software' > /dev/null ||
		die "'$wine' doesn't work with the prefix $prefix. Nothing was changed."
}

get_setting() {  # key name; prints the value
	run_wine reg query "$1" /v "$2" | tr -d '\r' |
		while read -r name type value; do [ "$type" = REG_SZ ] && printf '%s' "$value"; done
}

set_setting() { run_wine reg add "$1" /v "$2" /d "$3" /f > /dev/null; }

remove_setting() {  # key name
	run_wine reg delete "$1" /v "$2" /f > /dev/null
	[ -z "$(get_setting "$1" "$2")" ] || die "Can't remove Wine's setting for $2."
}

find_installed() {  # sets installed: the folder with the installed Wine's files, or nothing
	local dir drive
	installed=
	while IFS= read -r dir; do
		dir=${dir#*=}
		dir=${dir#'\??\'}
		dir=${dir//\\//}
		case $dir in
		unix/*) dir=${dir#unix} ;;
		[A-Za-z]:/*) drive=${dir:0:1} dir=$prefix/dosdevices/${drive,,}:${dir:2} ;;
		esac
		if is_builtin "$dir/x86_64-windows/msiexec.exe" &&
			is_builtin "$dir/i386-windows/msiexec.exe"; then
			installed=$dir
			return
		fi
	done < <(run_wine cmd /c 'set WINEDLLDIR' | tr -d '\r')
}

find_source() {  # file; sets source: Wine's own version of it, or nothing
	local path=$windows/$1 dir=x86_64-windows
	[ "${1%/*}" = syswow64 ] && dir=i386-windows
	if [ -n "$installed" ] && is_builtin "$installed/$dir/${1##*/}"; then
		source=$installed/$dir/${1##*/}
	elif is_builtin "$path"; then source=$path
	elif is_builtin "$path.orig"; then source=$path.orig
	else source=
	fi
}

# Wine opens some DLLs, sechost.dll among them, when the first program starts, and uses those until
# the last one has ended. Until then the iLok installer would still get the old file. Wine itself
# stops a few seconds after the last program.
wait_for_wine() {
	local server path
	path=$(command -v "$wine")
	for server in "${WINESERVER-}" "${path%/*}/wineserver" "$(readlink -f "$path")server" \
		"$installed/../../bin/wineserver" "$installed/wineserver" "$(command -v wineserver)"; do
		[ -f "$server" ] && [ -x "$server" ] || continue
		echo 'Waiting for Wine to stop...'
		WINEPREFIX=$prefix timeout 15 "$server" -w 2> /dev/null && return
		break
	done
	echo
	echo "IMPORTANT: Windows programs may still be running in $prefix."
	echo 'Close them all, including audio programs that use Windows plugins, and wait 10 seconds'
	echo 'before you go on. Until then, Wine keeps using the old files.'
	echo
}

# The prefix

is_changed() {  # file
	is_patched "$windows/$1" || is_builtin "$windows/$1.orig"
}

has_settings() {
	local names='msiexec\.exe|rundll32\.exe|sechost' name
	grep -qE "^\"($names)\"=\"native" "$prefix/user.reg" 2> /dev/null || return 1
	# Wine writes that file with a delay, so ask Wine too
	have_wine || return 0
	for name in msiexec.exe rundll32.exe sechost; do
		[ -z "$(get_setting "$overrides" "$name")" ] || return 0
	done
	[ -n "$(get_setting "$msiexec_overrides" sechost)" ]
}

build() {  # puts the patched files in $work
	local f path
	work=$(mktemp -d) || die "Can't create a temporary folder"
	trap 'rm -rf "${work:?}"' EXIT
	mkdir "$work/system32" "$work/syswow64"
	for f in $files $old_files; do
		path=$windows/$f
		find_source "$f"
		if [ -z "$source" ] ||
			{ [ -e "$path" ] && ! is_builtin "$path" && ! is_changed "$f"; }; then
			die "$path isn't Wine's own file, and there is no .orig backup of it." \
				'Nothing was changed.'
		fi
		case $f in $old_files) continue ;; esac
		cat "$source" > "$work/$f" && (patch_file "$work/$f") ||
			die "Can't patch $source. Nothing was changed."
	done
}

install_file() {  # source path
	# Copied next to it and renamed, so that a symlink is replaced and not written through
	cp "$1" "$2.new" && chmod 755 "$2.new" && mv -f "$2.new" "$2" || die "Can't write $2"
}

restore_file() {  # file
	local path=$windows/$1
	is_changed "$1" || return 0
	find_source "$1"
	if is_builtin "$path"; then
		rm -f "$path.orig"  # left over
		return
	elif [ -L "$path.orig" ] && is_builtin "$path.orig"; then
		mv -f "$path.orig" "$path" || die "Can't restore $path"
	elif [ -n "$source" ]; then
		install_file "$source" "$path"
		rm -f "$path.orig"
	else
		die "Can't restore $path: its .orig backup is gone, and Wine's own file wasn't found."
	fi
	echo "restored $path"
}

# Commands

apply() {
	local f path
	need_wine
	find_installed
	# Build everything first, so that a problem leaves the prefix as it was
	build
	# The earlier version's changes. The setting goes first: with it, Wine doesn't start any more
	# once the file is its own again.
	remove_setting "$overrides" sechost
	for f in $old_files; do restore_file "$f"; done
	for f in $files; do
		path=$windows/$f
		find_source "$f"
		if is_builtin "$path"; then
			mv -f "$path" "$path.orig" || die "Can't back up $path"
		elif ! { [ -L "$path.orig" ] && is_builtin "$path.orig"; } &&
			[ "$source" != "$path.orig" ]; then
			install_file "$source" "$path.orig"
		fi
		install_file "$work/$f" "$path"
		echo "patched  $path"
	done
	set_setting "$overrides" msiexec.exe native &&
		set_setting "$overrides" rundll32.exe native &&
		set_setting "$msiexec_overrides" sechost native,builtin ||
		die "Can't change Wine's settings: '$wine reg add' failed."
	wait_for_wine
	echo 'Done. Now run the iLok installer.'
}

undo() {
	local f
	need_wine
	find_installed
	# The settings go first: Wine can't run its own files with them
	remove_setting "$overrides" msiexec.exe
	remove_setting "$overrides" rundll32.exe
	remove_setting "$overrides" sechost
	remove_setting "$msiexec_overrides" sechost
	for f in $files $old_files; do restore_file "$f"; done
	wait_for_wine
	echo "Done. The prefix uses Wine's own files again."
}

find_state() {  # sets state
	local f changed=
	state=noprefix
	[ -d "$windows/syswow64" ] || return
	state=none
	for f in $files $old_files; do is_changed "$f" && changed=1; done
	[ -n "$changed" ] || has_settings || return
	state=outdated
	have_wine || return
	find_installed
	for f in $old_files; do is_changed "$f" && return; done
	(
		build
		for f in $files; do
			cmp -s "$work/$f" "$windows/$f" && exists "$windows/$f.orig" || exit 1
		done
	) 2> /dev/null || return
	[ "$(get_setting "$overrides" msiexec.exe)" = native ] &&
		[ "$(get_setting "$overrides" rundll32.exe)" = native ] &&
		[ -z "$(get_setting "$overrides" sechost)" ] &&
		[ "$(get_setting "$msiexec_overrides" sechost)" = native,builtin ] && state=current
}

state() {
	find_state
	echo "$state"
}

status() {
	local f path what
	for f in $files $old_files; do
		path=$windows/$f
		if [ ! -e "$path" ]; then what=missing
		elif is_builtin "$path"; then what="Wine's own"
		elif is_patched "$path"; then what=patched
		else what=replaced
		fi
		printf '%-10s %s\n' "$what" "$path"
	done
	find_state
	case $state in
	none) echo 'The iLok fix is not installed.' ;;
	current) echo 'The iLok fix is installed and up to date.' ;;
	outdated) echo 'The iLok fix is incomplete, or made for another version of Wine. Run "apply" to' \
		'update it, or "undo" to remove it.' ;;
	esac
}

ask_undo() {
	local answer=
	find_state
	case $state in noprefix | none) return 0 ;; esac
	echo "The iLok fix is still installed in $prefix."
	if [ -t 0 ] && [ -t 1 ]; then
		echo "iLok only needs it while its installer runs."
		printf 'Remove the iLok fix too? [y/N] '
		read -r answer
		echo
	fi
	case $answer in
	[Yy] | [Yy][Ee][Ss]) undo ;;
	*) return 1 ;;
	esac
}

main() {
	local tool command
	case ${1-} in
	apply | undo | status | state) command=$1 ;;
	ask-undo) command=ask_undo ;;
	*) die 'usage: bash ilok-wine-fix.sh apply | undo | status' ;;
	esac
	[ "$(id -u)" != 0 ] || die 'Run this as your normal user, not with sudo.'
	wine=${WINE:-wine}
	for tool in od dd mktemp cmp timeout; do
		command -v "$tool" > /dev/null || die "'$tool' was not found."
	done
	prefix=${WINEPREFIX:-$HOME/.wine}
	windows=$prefix/drive_c/windows
	installed=
	case $command in
	apply | undo | status)
		have_wine || [ "$command" = status ] || die "'$wine' was not found."
		[ ! -d "$windows" ] || [ -d "$windows/syswow64" ] ||
			die "$prefix is a 32-bit Wine prefix. iLok needs a 64-bit one."
		[ -d "$windows" ] ||
			die "No 64-bit Wine prefix at $prefix. Run 'wineboot' once to create it."
		;;
	esac
	"$command"
}

if [ "${BASH_SOURCE[0]}" = "$0" ]; then main "$@"; fi
