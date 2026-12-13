package bitnet

import beethoven._
import chisel3._

// Note: Legacy Beethoven's AcceleratorCore/Blackbox multi-command BeethovenIO
// overwrites cio_resp_valid with only the last command in Seq(...), silently
// dropping command 0's completion response. Multiplexing op=0 (load_act) and
// op=1 (run_gemv) through a single AccelCommand works around that bug cleanly
// while keeping bitnet_gemv_core.sv 100% unmodified.
class BitNetExecCmd extends AccelCommand("exec") {
  val op     = UInt(8.W)
  val addr_a = UInt(64.W)
  val addr_b = UInt(64.W)
  val n_rows = UInt(32.W)
  val n_cols = UInt(32.W)
}
