#!/usr/bin/env bash
# One-time ssh setup so scripts/rf.sh (and so every scripts/e*.sh) can start,
# kill and restart the servers on the other machines without a password.
#
# Run it on the machine you will run the experiments from (the controller), in
# the project directory, after putting the real hosts in the config files.
# It assumes the home directory is shared by all the machines, as on the
# Khoury Linux machines; for other clusters use --copy-id.
#
# Usage: scripts/setup_ssh.sh [--check | --copy-id | --remove] [CONF...]
#   CONF...    config files whose hosts need ssh (default: $CONF3 and $CONF5,
#              else conf/local3.conf conf/local5.conf: the ones e*.sh use)
#   (nothing)  set up, then test every host
#   --check    only test every host; change nothing
#   --copy-id  set up, then also install the key on each host with ssh-copy-id
#              (asks for your password once per host). Only needed when the
#              machines do NOT share one home directory.
#   --remove   undo everything this script added (on this home directory)
#
# What it changes, and nothing else:
#   ~/.ssh/id_raftfactory(.pub)  a new key for this project only, no passphrase.
#                                Existing keys (id_ed25519, id_rsa, ...) are not touched.
#   ~/.ssh/authorized_keys       appends that one public key (a backup is made first)
#   ~/.ssh/config                one marked block: use that key for the cluster hosts
#   permissions                  ~/.ssh 700, the files above 600, home not writable
#                                by group/others (sshd ignores keys otherwise)
#
# The test logs in to ONE host first and stops if that is refused, so a bad
# setup makes one failed login, not one per host (repeated failed logins can
# get you blocked automatically).
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
cd "$ROOT" || exit 1

SSHDIR="$HOME/.ssh"
KEY="$SSHDIR/id_raftfactory"
AK="$SSHDIR/authorized_keys"
CFG="$SSHDIR/config"
BEGIN_MARK="# >>> raftfactory (scripts/setup_ssh.sh) >>>"
END_MARK="# <<< raftfactory <<<"
STAMP="$(date +%Y%m%d-%H%M%S)"

die() { echo "ERROR: $*" >&2; exit 1; }
usage() { awk 'NR > 1 && /^#/ { sub(/^# ?/, ""); print; next } NR > 1 { exit }' "$0"; exit 0; }

# Same rule as scripts/rf.sh: these hosts are started without ssh.
is_local() {
	[ "$1" = 127.0.0.1 ] || [ "$1" = localhost ] || [ "$1" = "$(hostname)" ] ||
		[ "$1" = "$(hostname -f 2>/dev/null)" ]
}

MODE=setup
CONFS=""
for a in "$@"; do
	case "$a" in
		--check) MODE=check ;;
		--copy-id) MODE=copy ;;
		--remove) MODE=remove ;;
		-h|--help) usage ;;
		-*) die "unknown option $a (try $0 --help)" ;;
		*) CONFS="$CONFS $a" ;;
	esac
done
[ -n "$CONFS" ] || CONFS="${CONF3:-conf/local3.conf} ${CONF5:-conf/local5.conf}"
CONFS=" ${CONFS# }"	# one leading space, for the messages below

# Every remote host in the configs, once each, in order.
HOSTS=""
for c in $CONFS; do
	[ -f "$c" ] || die "config $c not found"
	for h in $(awk '!/^[[:space:]]*#/ && NF >= 3 { print $2 }' "$c"); do
		is_local "$h" && continue
		case " $HOSTS " in *" $h "*) ;; *) HOSTS="$HOSTS $h" ;; esac
	done
done
HOSTS="${HOSTS# }"

# Prints the config file without this script's block.
config_without_block() {
	awk -v b="$BEGIN_MARK" -v e="$END_MARK" '$0 == b { skip = 1; next } $0 == e { skip = 0; next } !skip' "$CFG"
}

# replace_file FILE NEWFILE: back FILE up and overwrite it in place (keeps its permissions).
replace_file() {
	cp "$1" "$1.bak-$STAMP" && cat "$2" > "$1" && rm -f "$2"
	echo "  (backup: $1.bak-$STAMP)"
}

if [ "$MODE" = remove ]; then
	echo "=== removing the raftfactory ssh setup from $SSHDIR"
	if [ -f "$KEY.pub" ] && [ -f "$AK" ] && grep -qxF "$(cat "$KEY.pub")" "$AK"; then
		grep -vxF "$(cat "$KEY.pub")" "$AK" > "$AK.tmp"
		replace_file "$AK" "$AK.tmp"
		echo "removed the raftfactory key from $AK"
	fi
	if [ -f "$CFG" ] && grep -qxF "$BEGIN_MARK" "$CFG"; then
		config_without_block > "$CFG.tmp"
		replace_file "$CFG" "$CFG.tmp"
		echo "removed the raftfactory block from $CFG"
	fi
	rm -f "$KEY" "$KEY.pub" && echo "deleted $KEY and $KEY.pub"
	echo "done. Your other keys and authorized_keys entries were not changed."
	echo "(if you used --copy-id, the key is still in authorized_keys on those hosts)"
	exit 0
fi

if [ -z "$HOSTS" ]; then
	echo "every host in$CONFS is this machine (127.0.0.1/localhost): no ssh is needed."
	exit 0
fi
command -v ssh > /dev/null || die "ssh not found"

if [ "$MODE" != check ]; then
	echo "=== setting up password-less ssh for: $HOSTS"
	mkdir -p "$SSHDIR"
	chmod 700 "$SSHDIR"
	chmod go-w "$HOME"

	if [ -f "$KEY" ]; then
		echo "key:              using existing $KEY"
	else
		ssh-keygen -q -t ed25519 -N "" -C "raftfactory $(whoami)@$(hostname)" -f "$KEY" < /dev/null ||
			die "ssh-keygen failed"
		echo "key:              created $KEY (no passphrase, readable only by you)"
	fi
	chmod 600 "$KEY"
	PUB="$(cat "$KEY.pub")"

	touch "$AK"
	if grep -qxF "$PUB" "$AK"; then
		echo "authorized_keys:  key already present"
	else
		cp "$AK" "$AK.bak-$STAMP"
		echo "$PUB" >> "$AK"
		echo "authorized_keys:  appended the key; existing entries kept (backup: $AK.bak-$STAMP)"
	fi
	chmod 600 "$AK"

	touch "$CFG"
	{
		config_without_block
		echo "$BEGIN_MARK"
		echo "Host $HOSTS"
		echo "    IdentityFile ~/.ssh/id_raftfactory"
		echo "$END_MARK"
	} > "$CFG.tmp"
	if cmp -s "$CFG" "$CFG.tmp"; then
		rm -f "$CFG.tmp"
		echo "ssh config:       block already up to date"
	else
		echo "ssh config:       set the cluster hosts to use the key"
		replace_file "$CFG" "$CFG.tmp"
	fi
	chmod 600 "$CFG"

	if [ "$MODE" = copy ]; then
		echo
		echo "=== installing the key on each host (asks for your password once per host)"
		for h in $HOSTS; do
			echo "--- $h"
			ssh-copy-id -i "$KEY.pub" -o StrictHostKeyChecking=accept-new "$h" ||
				die "ssh-copy-id to $h failed; fix that before going on"
		done
	fi
fi

# Test exactly as rf.sh connects, and check that the project is usable there.
echo
echo "=== testing ssh the way scripts/rf.sh does (BatchMode: no password prompts)"
MY_IPS=" $(hostname -I 2>/dev/null) "
TMP="$(mktemp)"
trap 'rm -f "$TMP"' EXIT
REMOTE="hostname; cd '$ROOT' 2> /dev/null || { echo NO_PROJECT; exit 0; }; \
./ctl now > /dev/null 2>&1 && echo CTL_OK || echo CTL_BAD"
OK=0
TOTAL=0
first=1
for h in $HOSTS; do
	TOTAL=$((TOTAL + 1))
	note=""
	case "$MY_IPS" in *" $h "*) note=" (this machine)" ;; esac
	if [ "$first" = 1 ]; then V=-v; else V=""; fi
	out="$(ssh $V -o BatchMode=yes -o StrictHostKeyChecking=no -o ConnectTimeout=5 "$h" "$REMOTE" 2> "$TMP" < /dev/null)"
	rc=$?
	if [ "$rc" = 255 ]; then
		echo "FAIL  $h$note: ssh could not log in"
		grep -E "Permission denied|Authentications that can continue|Offering public key|Connection timed out|Connection refused|No route to host|Could not resolve|Host key verification" "$TMP" |
			sed 's/^/        /' | tail -8
		if [ "$first" = 1 ]; then
			echo
			echo "Stopped after the first host so you do not collect more failed logins."
			echo "  Permission denied   -> the key is not accepted there. Run this script without"
			echo "                         --check first; if that was done, the machines may not share"
			echo "                         your home dir (try --copy-id) or key login is not allowed"
			echo "                         (ask the cluster's admins)."
			echo "  timed out / refused / no route / could not resolve"
			echo "                      -> wrong host or IP in the config, or that machine is down."
			exit 1
		fi
	else
		host="$(echo "$out" | head -1)"
		if echo "$out" | grep -q NO_PROJECT; then
			echo "FAIL  $h$note: logged in ($host), but $ROOT does not exist there"
		elif echo "$out" | grep -q CTL_BAD; then
			echo "FAIL  $h$note: logged in ($host), but ./ctl does not run there: run 'make clean && make'"
		else
			echo "ok    $h$note: logged in as $host, project found, binaries run"
			OK=$((OK + 1))
		fi
	fi
	first=0
done

echo
if [ "$OK" = "$TOTAL" ]; then
	echo "SSH SETUP: PASS ($OK of $TOTAL hosts). scripts/rf.sh and scripts/e*.sh can now reach every server."
	exit 0
fi
echo "SSH SETUP: FAIL ($OK of $TOTAL hosts ok). Fix the hosts marked FAIL, then: scripts/setup_ssh.sh --check$CONFS"
exit 1
