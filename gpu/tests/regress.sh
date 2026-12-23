# SPDX-License-Identifier: GPL-3.0-or-later

# On the device: ikernel's own guest tests with and without a GPU's host beside them, and the
# Metal device test with no GPU and with the record.
#   scripts/test-gpu.sh --script gpu/tests/regress.sh
# (which gives T, IK, HOST, ROOT, SOCKET, host_start and host_stop, and the test programs)
host_start
failed=0
mkdir -p s1
for t in foundation spawn fork xpcreply xpcburst workloops killed mementry portchurn; do
  for g in "" "--gpu $SOCKET"; do
    $IK --root $ROOT --scratch $T/s1 --panel-port 0 $g /usr/local/bin/$t > r.log 2>&1
    if grep -q '^done$' r.log; then
      echo "ok      $t ${g:+(gpu)}"
    else
      echo "FAILED  $t ${g:+(gpu)}"
      tail -3 r.log
      failed=1
    fi
  done
done
# A recorded device is enough to exercise the firmware's Metal queries, including
# the background app role RenderBox checks before drawing its first frame.
metaldev() {
  expected=$1
  message=$2
  shift 2
  $IK --root $ROOT --scratch $T/s1 --panel-port 0 "$@" /usr/local/bin/metaldev > r.log 2>&1
  result=$?
  if [ "$result" = "$expected" ] && grep -Fxq "metaldev: $message" r.log; then
    echo "ok      metaldev ${*:-without a GPU} (exit $result)"
  else
    echo "FAILED  metaldev ${*:-without a GPU} (exit $result, expected $expected)"
    tail -5 r.log
    failed=1
  fi
}
metaldev 1 "no Metal device"
metaldev 0 done --gpu-record "$T/adreno840.igdv"
host_stop
exit "$failed"
