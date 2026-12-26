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
#    a service without failure actions.
#
# 3. sechost.dll (64-bit): wraps ControlService. An iLok update first removes the old version, and
#    Wine then asks iLok's service to stop, but doesn't wait for it. The service never finishes
#    stopping under Wine, so the update can't create it again and fails with 0x80070643. After a
#    stop request, the wrapper waits up to 15 seconds for the service to stop. If it is still
#    stopping then, it ends the service's process.
#
# Only msiexec.exe is told to use the copies of sechost.dll.
#
# Each patched copy also loses Wine's "builtin" marker, and gets a DllOverrides entry, so that
# Wine loads it instead of its own.
#
# Wine doesn't update patched files when it is upgraded, so they are always made from the files of
# the Wine that is installed now, and "state" compares them with those.
#
# An earlier version of this fix set the sechost override for every program. Applying and undoing
# both remove that.

files='system32/msiexec.exe system32/rundll32.exe system32/sechost.dll
       syswow64/msiexec.exe syswow64/rundll32.exe syswow64/sechost.dll'
overrides='HKCU\Software\Wine\DllOverrides'
msiexec_overrides='HKCU\Software\Wine\AppDefaults\msiexec.exe\DllOverrides'
marker=57696e65206275696c74696e20444c4c  # "Wine builtin DLL"

die() { printf '%s\n' "$*" >&2; exit 1; }

# Reading and writing binary files

hex() { od -An -v -tx1 -j"$2" -N"$3" "$1" | tr -d ' \n'; }                       # file offset size
u16() { od -An -v -tu2 -j"$2" -N2 "$1" | tr -d ' \n'; }                          # file offset
u32() { od -An -v -tu4 -j"$2" -N4 "$1" | tr -d ' \n'; }                          # file offset
name_hex() { printf '%s\0' "$1" | od -An -v -tx1 | tr -d ' \n'; }                  # zero-ended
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
query_wrapper() {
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

# x86-64 code for ControlService(service, control, status).
# Arguments: its address, the addresses of Wine's function and of QueryServiceStatusEx, and those of
# the pointers to GetModuleHandleW, GetProcAddress and Sleep. Sets code.
control_wrapper() {
	local a=$1 o=$2 query=$3 module=$4 proc=$5 sleep=$6
	code=83fa01                              # cmp edx, 1                SERVICE_CONTROL_STOP
	code+=7405                               # je stop
	code+=e9$(le32 $((o - a - 0x0a)))        # jmp original
	code+=5356574883ec70                     # stop: push rbx, rsi, rdi; sub rsp, 0x70
	code+=4889cb                             # mov rbx, rcx              service
	code+=e8$(le32 $((o - a - 0x19)))        # call original
	code+=89c7                               # mov edi, eax              its result
	code+=658b04256800000089442468           # save the last error
	code+=31f6                               # xor esi, esi              tenths of a second
	code+=4889d931d2                         # again: mov rcx, rbx; xor edx, edx
	code+=4c8d44243041b924000000             # lea r8, [rsp+0x30]; mov r9d, 36  the status
	code+=488d4424284889442420               # fifth argument: &needed
	code+=e8$(le32 $((query - a - 0x48)))    # call QueryServiceStatusEx
	code+=85c00f84c5000000                   # test eax, eax; je done
	code+=8b442434                           # mov eax, [rsp+0x34]       the state
	code+=83f8010f84b8000000                 # cmp eax, 1; je done       SERVICE_STOPPED
	code+=83f8037419                         # cmp eax, 3; je pending    SERVICE_STOP_PENDING
	code+=85ff0f84ab000000                   # test edi, edi; je done    it refused to stop
	code+=81fe960000000f839f000000           # cmp esi, 150; jae done    it ignores the request
	code+=e980000000                         # jmp next
	code+=81fe960000007578                   # pending: cmp esi, 150; jne next
	code+=f6442430107471                     # is it a process of its own? if not: je next
	code+=488d0d9a000000                     # lea rcx, "kernel32.dll"
	code+=ff15$(le32 $((module - a - 0x97))) # call GetModuleHandleW
	code+=48894424584889c1                   # mov [rsp+0x58], rax; mov rcx, rax
	code+=488d159f000000                     # lea rdx, "OpenProcess"
	code+=ff15$(le32 $((proc - a - 0xac)))   # call GetProcAddress
	code+=b90100000031d2                     # mov ecx, 1; xor edx, edx  PROCESS_TERMINATE
	code+=448b44244c                         # mov r8d, [rsp+0x4c]       the process id
	code+=ffd04885c0743c                     # call OpenProcess; test rax, rax; je next
	code+=4889442460488b4c2458               # mov [rsp+0x60], rax; mov rcx, [rsp+0x58]
	code+=488d1581000000                     # lea rdx, "TerminateProcess"
	code+=ff15$(le32 $((proc - a - 0xd6)))   # call GetProcAddress
	code+=488b4c2460ba2b040000ffd0           # call TerminateProcess     ERROR_PROCESS_ABORTED
	code+=488b4c2458                         # mov rcx, [rsp+0x58]
	code+=488d1574000000                     # lea rdx, "CloseHandle"
	code+=ff15$(le32 $((proc - a - 0xf4)))   # call GetProcAddress
	code+=488b4c2460ffd0                     # call CloseHandle
	code+=ffc681fec80000007710               # next: inc esi; cmp esi, 200; ja done
	code+=b964000000                         # mov ecx, 100
	code+=ff15$(le32 $((sleep - a - 0x110))) # call Sleep
	code+=e914ffffff                         # jmp again
	code+=8b44246865890425680000             # done: restore the last error
	code+=0089f8                             # mov eax, edi
	code+=4883c4705f5e5bc3                   # restore the registers; ret
	code+=6b00650072006e0065006c00330032002e0064006c006c000000  # L"kernel32.dll"
	code+=$(name_hex OpenProcess)$(name_hex TerminateProcess)$(name_hex CloseHandle)
}

read_sections() {  # sets optional, directories, table, the sections and the end of the image
	local i s last
	read_header "$1"
	count=$(u16 "$1" $((pe + 6)))
	optional=$((pe + 24))
	table=$((optional + $(u16 "$1" $((pe + 20)))))
	section_align=$(u32 "$1" $((optional + 32)))
	file_align=$(u32 "$1" $((optional + 36)))
	case $(u16 "$1" $((pe + 4))) in
	332) machine=i386 directories=$((optional + 96)) ;;
	34404) machine=x86_64 directories=$((optional + 112)) ;;
	*) die "$1 is for another processor" ;;
	esac
	end=0 virtual_size=() address=() raw_size=() raw=()
	for ((i = 0; i < count; i++)); do
		s=($(od -An -v -tu4 -j$((table + 40 * i + 8)) -N16 "$1"))
		virtual_size[i]=${s[0]} address[i]=${s[1]} raw_size[i]=${s[2]} raw[i]=${s[3]}
		last=$((s[1] + (s[0] > s[2] ? s[0] : s[2])))
		((last > end)) && end=$last
	done
}

find_export() {  # file name; sets original (its address) and entry (where the file has that)
	local exports_rva exports_size exports functions names ordinals total rvas i
	local name=$(name_hex "$2")
	exports_rva=$(u32 "$1" "$directories")
	exports_size=$(u32 "$1" $((directories + 4)))
	file_offset "$exports_rva"; exports=$offset
	file_offset "$(u32 "$1" $((exports + 28)))"; functions=$offset
	file_offset "$(u32 "$1" $((exports + 32)))"; names=$offset
	file_offset "$(u32 "$1" $((exports + 36)))"; ordinals=$offset
	total=$(u32 "$1" $((exports + 24)))
	rvas=($(od -An -v -tu4 -j"$names" -N$((4 * total)) "$1"))
	for ((i = 0; i < total; i++)); do
		file_offset "${rvas[i]}"
		[ "$(hex "$1" "$offset" $((${#name} / 2)))" = "$name" ] || continue
		entry=$((functions + 4 * $(u16 "$1" $((ordinals + 2 * i)))))
		original=$(u32 "$1" "$entry")
		((original < exports_rva || original >= exports_rva + exports_size)) ||
			die "$2 is forwarded to another file in $1"
		return
	done
	die "$2 not found in $1"
}

find_import() {  # 64-bit file, name; sets pointer: the address of the pointer to that function
	local name=$(name_hex "$2") descriptor s thunks i
	file_offset "$(u32 "$1" $((directories + 8)))"
	for ((descriptor = offset; ; descriptor += 20)); do
		s=($(od -An -v -tu4 -j"$descriptor" -N20 "$1"))
		((s[3] != 0)) || break
		file_offset $((s[0] ? s[0] : s[4]))
		thunks=($(od -An -v -tu4 -j"$offset" -N8192 "$1"))
		for ((i = 0; thunks[i] || thunks[i + 1]; i += 2)); do
			((thunks[i + 1] == 0)) || continue  # imported by number
			file_offset "${thunks[i]}"
			[ "$(hex "$1" $((offset + 2)) $((${#name} / 2)))" = "$name" ] || continue
			pointer=$((s[4] + 4 * i))
			return
		done
	done
	die "$2 is not imported by $1"
}

patch_sechost() {
	local f=$1 header rva length padded start query module proc
	read_sections "$f"
	header=$((table + 40 * count))
	((header + 40 <= $(u32 "$f" $((optional + 60))))) &&
		[ -z "$(hex "$f" "$header" 40 | tr -d 0)" ] || die "no room for another section in $f"
	rva=$(align "$end" "$section_align")
	if [ "$machine" = i386 ]; then
		find_export "$f" QueryServiceConfig2W
		query_wrapper "$rva" "$original"
	else
		find_import "$f" GetModuleHandleW; module=$pointer
		find_import "$f" GetProcAddress; proc=$pointer
		find_import "$f" Sleep
		find_export "$f" QueryServiceStatusEx; query=$original
		find_export "$f" ControlService
		control_wrapper "$rva" "$original" "$query" "$module" "$proc" "$pointer"
	fi

	# Add the wrapper as a new section, and point the export table to it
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
	for f in $files; do
		path=$windows/$f
		find_source "$f"
		if [ -z "$source" ] ||
			{ [ -e "$path" ] && ! is_builtin "$path" && ! is_changed "$f"; }; then
			die "$path isn't Wine's own file, and there is no .orig backup of it." \
				'Nothing was changed.'
		fi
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
	remove_setting "$overrides" sechost  # from the earlier version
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
	for f in $files; do restore_file "$f"; done
	wait_for_wine
	echo "Done. The prefix uses Wine's own files again."
}

find_state() {  # sets state
	local f changed=
	state=noprefix
	[ -d "$windows/syswow64" ] || return
	state=none
	for f in $files; do is_changed "$f" && changed=1; done
	[ -n "$changed" ] || has_settings || return
	state=outdated
	have_wine || return
	find_installed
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
	for f in $files; do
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
	outdated) echo 'The iLok fix is incomplete, or made by an older version of this script or for' \
		'another version of Wine. Run "apply" to update it, or "undo" to remove it.' ;;
	esac
}

ask_undo() {
	local answer=
	find_state
	case $state in noprefix | none) return 0 ;; esac
	echo "The iLok fix is still installed in $prefix."
	if [ -t 0 ] && [ -t 1 ]; then
		echo "iLok only needs it to install, update or remove iLok License Manager."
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
