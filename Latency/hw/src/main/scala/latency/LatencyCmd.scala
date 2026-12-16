package latency

import beethoven._
import chisel3._

/** One request: wait `delay_cycles` cycles, then respond (0 = empty round trip). */
class LatencyCmd extends AccelCommand("wait") {
  val delay_cycles = UInt(32.W)
}
