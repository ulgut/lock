#!/usr/bin/env bash
set -euo pipefail
if [[ $# != 3 && $# != 4 ]]; then
    echo "usage: CLOUDLAB_RUN=dir SHERMAN_LOGS=dir $0 BACKEND MEMCACHED_PORT UPDATES_PER_WRITER [hot|uniform|zipf]" >&2
    exit 2
fi
s=${CLOUDLAB_RUN:?set CLOUDLAB_RUN to the directory with remote-dir and host keys}
d=${SHERMAN_LOGS:?set SHERMAN_LOGS to the local output directory}
r=$(head -1 "$s/remote-dir")
user=${CLOUDLAB_USER:-tuglu}
backend=$1
port=$2
updates=$3
workload=${4:-hot}
case $workload in hot) locks=1 ;; uniform|zipf) locks=64 ;; *) exit 2 ;; esac
case $backend in native|native-split|cas|mu|handoff) ;; *) exit 2 ;; esac
[[ $port =~ ^[1-9][0-9]{3,4}$ && $port -le 65435 && $updates =~ ^[1-9][0-9]{0,7}$ ]] || exit 2
key=sh-$port
localrun="$d/$backend-$port"
if [[ $workload != hot ]]; then localrun="$d/$workload-$backend-$port"; fi
mkdir -p "$d"
mkdir "$localrun"
# Verbs bootstrap uses a separate TCP port from memcached.
ibport=$((port+100))
opts=(-o BatchMode=yes -o StrictHostKeyChecking=yes -o ConnectTimeout=6 -o ServerAliveInterval=4 -o ServerAliveCountMax=1)
ssh_host() {
    local n=$1; shift
    ssh -n "${opts[@]}" -o "UserKnownHostsFile=$s/apt$n.keys ~/.ssh/known_hosts" "$user@apt$n.apt.emulab.net" "$@"
}
transfer() {
    local n=$1; shift
    scp -q "${opts[@]}" -o "UserKnownHostsFile=$s/apt$n.keys ~/.ssh/known_hosts" "$@"
}
peers='1@10.10.1.13,2@10.10.1.9,3@10.10.1.10,4@10.10.1.5,5@10.10.1.7'
for n in 141 176 177; do ssh_host "$n" "mkdir -p '$r/sherman/$key/build'"; done
pids=()
cleanup() {
    for n in "${hosts[@]}"; do
        ssh_host "$n" "for kind in mem lock app; do f='$r/sherman/$key'/\$kind.pid; if test -s \"\$f\"; then p=\$(head -1 \"\$f\"); if ps -p \"\$p\" -o args= | grep -E '(^|[ =])($port|$ibport)( |$)' | grep -F 'timeout --kill-after'; then kill \"\$p\" 2>/dev/null || true; fi; fi; done" >/dev/null 2>&1 || true
    done
    for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null || true; done
}
hosts=(141 176 177)
if [[ $backend != native && $backend != native-split ]]; then hosts+=(147 149); fi
trap cleanup EXIT
ssh_host 141 "echo \$\$ > '$r/sherman/$key/mem.pid'; exec timeout --kill-after=5 105 '$r/sherman/deps/usr/bin/memcached' -l 10.10.1.13 -p $port -m 16 -U 0" > "$localrun/mem.log" 2>&1 &
pids+=("$!")
ssh_host 141 "python3 - $port <<'PY'
import socket, sys, time
for _ in range(40):
    try:
        with socket.create_connection(('10.10.1.13', int(sys.argv[1])), timeout=1) as conn:
            conn.sendall(b'set serverNum 0 0 1\r\n0\r\nset clientNum 0 0 1\r\n0\r\n')
            f = conn.makefile('rb')
            assert [f.readline().strip(), f.readline().strip()] == [b'STORED', b'STORED']
        break
    except OSError:
        time.sleep(.25)
else:
    raise SystemExit('memcached did not start')
PY"
memlock='sudo -n prlimit --memlock=4294967296:4294967296 -- setpriv --reuid=$(id -u) --regid=$(id -g) --init-groups'
lock_memlock=${memlock//4294967296/1073741824}
if [[ $backend != native && $backend != native-split ]]; then
    id=0
    for n in 141 147 149; do
        id=$((id+1)); exe="$r/lock_server"; [[ $id != 1 ]] || exe="$r/lock/build/lock_server"
        ssh_host "$n" "mkdir -p '$r/sherman/$key'; echo \$\$ > '$r/sherman/$key/lock.pid'; exec timeout --kill-after=5 95 $lock_memlock '$exe' --backend=$backend --node-id=$id --device=mlx4_0 --peers=$peers --replicas=1,2,3 --clients=4,5 --tcp-port=$ibport --locks=$locks" > "$localrun/lock$n.log" 2>&1 &
        pids+=("$!")
    done
fi
first=${#pids[@]}
for n in 176 177; do
    id=$((n-172))
    ssh_host "$n" "printf '10.10.1.13\\n%s\\n' '$port' > '$r/sherman/$key/memcached.conf'; echo \$\$ > '$r/sherman/$key/app.pid'; cd '$r/sherman/$key/build'; exec timeout --kill-after=5 90 $memlock env LD_LIBRARY_PATH='$r/sherman/dist/lib' stdbuf -oL -eL '$r/sherman/dist/sherman-hot-leaf' $backend $id '$peers' $ibport $updates $workload" > "$localrun/app$id.log" 2>&1 &
    pids+=("$!")
    if [[ $n == 176 ]]; then
        ssh_host 141 "python3 - $port <<'PY'
import socket, sys, time
for _ in range(80):
    with socket.create_connection(('10.10.1.13', int(sys.argv[1])), timeout=1) as conn:
        conn.sendall(b'get serverNum\r\n')
        f = conn.makefile('rb')
        if f.readline().startswith(b'VALUE ') and f.readline().strip() == b'1':
            break
    time.sleep(.1)
else:
    raise SystemExit('DSM node 0 did not enroll')
PY"
    fi
done
rc=0
for pid in "${pids[@]:$first}"; do wait "$pid" || rc=1; done
for n in 176 177; do
    id=$((n-172)); grep '^SHERMAN_HOT_OK' "$localrun/app$id.log" || rc=1
    transfer "$n" "$user@apt$n.apt.emulab.net:$r/sherman/$key/build/hot-leaf-latencies.csv" "$localrun/latency$id.csv" || rc=1
    if [[ $workload != hot ]]; then
        transfer "$n" "$user@apt$n.apt.emulab.net:$r/sherman/$key/build/leaf-lookup.csv" "$localrun/lookup$id.csv" || rc=1
    fi
done
exit "$rc"
