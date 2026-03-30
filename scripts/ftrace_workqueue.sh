#!/bin/bash
# ftrace_workqueue.sh - Trace workqueue execution with IRQ state flags
#
# Usage:
#   sudo ./ftrace_workqueue.sh start              # begin tracing
#   sudo ./ftrace_workqueue.sh stop               # stop tracing
#   sudo ./ftrace_workqueue.sh dump               # write trace to file and show suspicious items
#   sudo ./ftrace_workqueue.sh status             # show current ftrace config
#   sudo ./ftrace_workqueue.sh callgraph <func>   # trace call graph for a specific function
#   sudo ./ftrace_workqueue.sh reset              # restore ftrace to defaults

TRACEFS=/sys/kernel/debug/tracing
EVENTS="workqueue:workqueue_execute_start workqueue:workqueue_execute_end"

die() { echo "ERROR: $*" >&2; exit 1; }
require_root() { [ "$(id -u)" -eq 0 ] || die "root required"; }

cmd_start() {
    require_root
    [ -d "$TRACEFS" ] || die "tracefs not mounted — is CONFIG_FTRACE enabled?"

    # Clear old data
    echo > "$TRACEFS/trace"

    # Enable workqueue events
    echo > "$TRACEFS/set_event"
    for event in $EVENTS; do
        echo "$event" >> "$TRACEFS/set_event"
        echo "  enabled: $event"
    done

    # Optional: trace IRQ handler entry/exit to correlate IRQ state changes
    # echo "irq:irq_handler_entry" >> "$TRACEFS/set_event"
    # echo "irq:irq_handler_exit"  >> "$TRACEFS/set_event"

    # Show irq-info in trace output (exposes d=irq-off flag)
    echo "irq-info" >> "$TRACEFS/trace_options" 2>/dev/null || true

    echo 1 > "$TRACEFS/tracing_on"

    echo "=== ftrace workqueue tracing started ==="
    echo "Work items running with IRQs off show 'd....' in the flags column."
    echo "Stop:  sudo $0 stop"
    echo "Dump:  sudo $0 dump"
}

cmd_stop() {
    require_root
    echo 0 > "$TRACEFS/tracing_on"
    echo "=== tracing stopped ==="
}

cmd_dump() {
    require_root
    local outfile="ftrace_wq_$(date +%Y%m%d_%H%M%S).txt"

    echo "=== Workqueue trace ===" | tee "$outfile"
    echo "Timestamp: $(date)" | tee -a "$outfile"
    echo "" | tee -a "$outfile"

    echo "# Trace flags: d=irq-off, n=need-resched, h=hardirq, s=softirq" | tee -a "$outfile"
    echo "# 'd....' on a workqueue_execute_end line means the work returned with IRQs off" | tee -a "$outfile"
    echo "" | tee -a "$outfile"

    cat "$TRACEFS/trace" | tee -a "$outfile"

    echo ""
    echo "=== Suspicious items (work executing with IRQs disabled) ==="
    grep "workqueue_execute" "$outfile" | grep " d\.\.\." || echo "(none)"

    echo ""
    echo "Full output saved to: $outfile"
}

cmd_status() {
    require_root
    echo "=== ftrace current config ==="
    echo "tracing_on: $(cat $TRACEFS/tracing_on)"
    echo ""
    echo "active events:"
    cat "$TRACEFS/set_event" | grep -v "^#" | grep -v "^$"
    echo ""
    echo "buffer size (kb):"
    cat "$TRACEFS/buffer_size_kb" 2>/dev/null || echo "(unavailable)"
}

# Trace the call graph of a specific work function
cmd_callgraph() {
    require_root
    local func="${1:-}"
    [ -z "$func" ] && die "usage: $0 callgraph <function_name>"

    echo > "$TRACEFS/trace"
    echo "function_graph" > "$TRACEFS/current_tracer"
    echo "$func" > "$TRACEFS/set_graph_function"
    echo 1 > "$TRACEFS/tracing_on"

    echo "=== call graph tracing started for: $func ==="
    echo "Stop and dump: sudo $0 stop && sudo $0 dump"
}

cmd_reset() {
    require_root
    echo 0 > "$TRACEFS/tracing_on"
    echo > "$TRACEFS/set_event"
    echo "nop" > "$TRACEFS/current_tracer" 2>/dev/null || true
    echo > "$TRACEFS/set_graph_function" 2>/dev/null || true
    echo > "$TRACEFS/trace"
    echo "=== ftrace reset to defaults ==="
}

case "${1:-help}" in
    start)     cmd_start ;;
    stop)      cmd_stop ;;
    dump)      cmd_dump ;;
    status)    cmd_status ;;
    callgraph) cmd_callgraph "$2" ;;
    reset)     cmd_reset ;;
    help|*)
        echo "Usage: $0 {start|stop|dump|status|callgraph <func>|reset}"
        echo ""
        echo "  start              - begin tracing workqueue execution events"
        echo "  stop               - stop tracing"
        echo "  dump               - write trace to file, highlight suspicious items"
        echo "  status             - show current ftrace configuration"
        echo "  callgraph <func>   - trace call graph for a specific function"
        echo "  reset              - restore ftrace to default state"
        ;;
esac
