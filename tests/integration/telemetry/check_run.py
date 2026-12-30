#!/usr/bin/env python3
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Run a telemetry sim app (which flushes the ch1 ring to $KICKOS_TRACE_FILE at
# shutdown), then decode + structurally assert the trace. Used by CI gate 3. With a number of
# boards, that many run at once and each writes a trace of its own, $KICKOS_TRACE_FILE.<board>.

import subprocess
import sys
import tempfile
import os

if len(sys.argv) < 3:
    sys.stderr.write("usage: check_run.py <app> <kicktrace.py> [<boards>]\n")
    sys.exit(2)

app = sys.argv[1]
kicktrace = sys.argv[2]

with tempfile.TemporaryDirectory() as d:
    trace = os.path.join(d, "trace.bin")
    env = dict(os.environ, KICKOS_TRACE_FILE=trace)
    traces = [trace]
    if len(sys.argv) > 3:
        env["KICKOS_SIM_INSTANCES"] = sys.argv[3]
        traces = ["%s.%d" % (trace, board) for board in range(int(sys.argv[3]))]
    out = subprocess.run([app], env=env, capture_output=True, text=True, timeout=30)
    sys.stdout.write(out.stdout)
    sys.stderr.write(out.stderr)
    if out.returncode != 0:
        print("app exited nonzero: %d" % out.returncode)
        sys.exit(1)
    if sorted(os.listdir(d)) != sorted(os.path.basename(t) for t in traces):
        print("the run wrote %s" % os.listdir(d))
        sys.exit(1)
    verdict = 0
    for trace in traces:
        rc = subprocess.run([sys.executable, kicktrace, trace, "--assert-structural"])
        verdict = verdict or rc.returncode
        # The summary is for the CI log; the verdict is the assert run's status above.
        subprocess.run([sys.executable, kicktrace, trace, "--summary"])
    sys.exit(verdict)
