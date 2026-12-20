#!/sbin/sh
# Restore the original Myron partition set after an experimental installation.
# No partition is written until all payloads and targets have been checked.
outfd=$2
zip=$3
case "$outfd" in ''|*[!0-9]*) exit 1 ;; esac
# Recovery may pass a descriptor above 9. Some shells reject >&N for N >= 10.
ui() { printf 'ui_print %s\nui_print\n' "$*" > "/proc/self/fd/$outfd"; }
fail() { ui "ERROR: $*"; exit 1; }

[ -n "$zip" ] || fail "Missing ZIP"
for tool in getprop unzip sha256sum blockdev dd readlink wc sync; do
    command -v "$tool" >/dev/null 2>&1 || fail "Missing recovery tool $tool"
done
[ "$(getprop ro.product.device)" = myron ] || fail "Device is not myron"
slot=$(getprop ro.boot.slot_suffix)
case "$slot" in _a|_b) ;; *) fail "Cannot determine active slot" ;; esac

tmp=/tmp/myron-kernel-$$
(umask 077; mkdir "$tmp") || fail "Cannot create temporary directory"
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' HUP INT TERM
parts="system_dlkm vendor_dlkm vendor_boot boot vbmeta_system vbmeta"

unknown=0
changed=0
for part in $parts; do
    unzip -p "$zip" "kernel/$part.meta" > "$tmp/$part.meta" || fail "Cannot read $part metadata"
    IFS=' ' read -r size hash < "$tmp/$part.meta" || fail "Invalid $part metadata"
    case "$size" in ''|*[!0-9]*) fail "Invalid $part size" ;; esac
    case "$hash" in *[!0-9a-f]*|'') fail "Invalid $part hash" ;; esac
    [ "${#hash}" -eq 64 ] || fail "Invalid $part hash length"
    unzip -p "$zip" "kernel/$part.img" > "$tmp/$part.img" || fail "Cannot extract $part"
    actual=$(sha256sum "$tmp/$part.img") || fail "Cannot hash $part"
    [ "${actual%% *}" = "$hash" ] || fail "Hash mismatch for $part"
    case "$part" in
        system_dlkm|vendor_dlkm) bases="/dev/block/mapper /dev/block/by-name /dev/block/bootdevice/by-name" ;;
        *) bases="/dev/block/by-name /dev/block/bootdevice/by-name" ;;
    esac
    target=
    for base in $bases; do
        if [ -b "$base/${part}${slot}" ]; then
            target="$base/${part}${slot}"
            break
        fi
    done
    [ -n "$target" ] || fail "Missing block device for $part$slot"
    readonly=$(blockdev --getro "$target") || fail "Cannot check write access for $part"
    [ "$readonly" = 0 ] || fail "$part is read-only"
    capacity=$(blockdev --getsize64 "$target") || fail "Cannot read size of $part"
    [ "$capacity" = "$size" ] || fail "Partition size mismatch for $part"
    bytes=$(wc -c < "$tmp/$part.img") || fail "Cannot size $part"
    [ "$bytes" -eq "$size" ] || fail "Image size mismatch for $part"
    unzip -p "$zip" "kernel/$part.base-sha256" > "$tmp/$part.base-sha256" || fail "Cannot read base hash"
    IFS= read -r base_hash < "$tmp/$part.base-sha256" || fail "Invalid base hash"
    case "$base_hash" in *[!0-9a-f]*|'') fail "Invalid base hash" ;; esac
    [ "${#base_hash}" -eq 64 ] || fail "Invalid base hash length"
    current=$(sha256sum "$target") || fail "Cannot hash current $part"
    actual_hash=${current%% *}
    IFS=' ' read -r original_size original_hash < "$tmp/$part.meta" || fail "Cannot read original hash"
    if [ "$actual_hash" = "$original_hash" ]; then
        :
    elif [ "$actual_hash" = "$base_hash" ]; then
        changed=$((changed + 1))
    else
        unknown=$((unknown + 1))
        changed=$((changed + 1))
        [ "$unknown" -le 1 ] || fail "More than one unrecognized partition"
        ui "One possibly interrupted partition: $part"
    fi
    if [ "$actual_hash" != "$original_hash" ]; then
        : > "$tmp/$part.needs-restore" || fail "Cannot mark $part"
    fi
    resolved=$(readlink -f "$target") || fail "Cannot resolve $part"
    for previous in "$tmp"/*.target; do
        [ -f "$previous" ] || continue
        IFS= read -r previous_target < "$previous" || fail "Cannot read target"
        previous_resolved=$(readlink -f "$previous_target") || fail "Cannot resolve target"
        [ "$previous_resolved" != "$resolved" ] || fail "Duplicate block device"
    done
    while read -r source mountpoint rest; do
        case "$source" in /dev/block/*)
            mounted=$(readlink -f "$source") || continue
            [ "$mounted" != "$resolved" ] || fail "$part is mounted at $mountpoint"
        esac
    done < /proc/mounts
    printf '%s\n' "$target" > "$tmp/$part.target" || fail "Cannot save target"
done

[ "$changed" -gt 0 ] || { ui "Original partitions already present"; exit 0; }
ui "Restoring original Myron partitions on slot $slot"
for part in $parts; do
    [ -f "$tmp/$part.needs-restore" ] || continue
    IFS= read -r target < "$tmp/$part.target" || fail "Cannot read target"
    ui "Writing $part"
    dd if="$tmp/$part.img" of="$target" bs=4M conv=fsync || fail "Write failed for $part"
    IFS=' ' read -r size expected < "$tmp/$part.meta" || fail "Cannot read $part metadata"
    actual=$(sha256sum "$target") || fail "Cannot verify written $part"
    [ "${actual%% *}" = "$expected" ] || fail "Readback mismatch for $part"
done
sync
ui "Restoration complete"
exit 0
